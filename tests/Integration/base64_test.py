"""Cross-check a real binary transformation and repair a padding bug through MCP."""

import argparse
import base64
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client
from base64_filter import ALPHABET, DIGIT, GROUP, GROUP_RULE, MAIN, MAIN_RULE, MAX_INPUT, SOLVER


def command(*args, data=b"", status=0):
    p = subprocess.run(args, input=data, capture_output=True, timeout=120, check=False)
    assert p.returncode == status, (p.returncode, p.stdout[:1200], p.stderr[-4000:])
    assert not (p.stdout if status else p.stderr)
    return p.stderr if status else p.stdout


def check_mcp(mcp, db):
    with Client(mcp, db, "-O2", *SOLVER, "--policy", "release", "--structured-only") as client:
        call = client.call
        report = call("verify", verbose=True)
        assert report["stats"]["query_executions"] == 0 and report["reproducible_artifacts"] == 3
        assert sum(e["status"] == "proven" for e in report["results"]) == 3
        assert call("verify", policy="critical")["stats"]["query_executions"] == 0
        assert call("query", id=MAIN_RULE, fields=["invariant"])["invariant"][0] == "and"
        digits = call("execute", id=DIGIT, inputs=[[i] for i in range(64)])
        assert bytes(digits["results"]) == ALPHABET.encode()
        assert "".join(page["data"] for page in digits["outputs"]) == ALPHABET
        full = bytes(range(256))
        observed = call(
            "execute", id=GROUP, input={"hex": full.hex()}, inputs=[[i] for i in range(256)]
        )
        assert observed["stats"]["jit_links"] == 1
        for start, row in enumerate(observed["outputs"]):
            assert row["data"].encode() == base64.b64encode(full[start : start + 3])
        # Re-read group zero instead of group one. The loop stays in bounds,
        # the count is right, and both helpers still meet their contracts.
        assert "proof_index" in call("describe", topic="contract")
        tx = call("begin")["tx"]
        choices = call("expressions", tx=tx, id=MAIN, target=GROUP)
        assert choices["total"] == 1
        path = choices["items"][0]["path"] + "/2"
        original = call("expressions", tx=tx, id=MAIN, path=path, verbose=True)["body"]
        broken = ["if", ["eq", ["local", 1], 1], 0, original]
        call(
            "mutate",
            tx=tx,
            id=MAIN,
            if_revision=choices["revision"],
            edits=[{"path": path, "body": broken}],
        )
        wrong_group = call("verify", tx=tx, id=MAIN_RULE, error=True, verbose=True)
        assert wrong_group["stats"]["queries"]["verify_contract"]["nodes"] == [MAIN_RULE]
        assert wrong_group["stats"]["test_executions"] == 0
        finding = wrong_group["results"][0]
        assert finding["status"] == "unknown" and not finding["reusable"], finding
        witness = finding["details"]["counterexample"]
        assert witness["phase"] == "step" and witness["reason"] == "invariant_step"
        assert witness["index"] == witness["proof_index"] == 1
        issue = call("execute", tx=tx, id=MAIN, args=[], input="abcdef")
        assert issue["output"]["data"] == "YWJjYWJj" and issue["result"] == 8
        call("abort", tx=tx)
        assert call("verify")["stats"]["query_executions"] == 0

        # Return length stays four. Violate the output guarantee in the
        # fourth position, then locate the exact emitted byte and repair it.
        tx = call("begin")["tx"]
        choices = call("expressions", tx=tx, id=GROUP, operation="emit")
        assert choices["total"] == 2
        wrong = choices["items"][-1]["path"] + "/1"
        patch = call(
            "mutate",
            tx=tx,
            id=GROUP,
            if_revision=choices["revision"],
            edits=[{"path": wrong, "body": 63}],
        )
        rejected = call("commit", tx=tx, error=True)
        assert "committed" not in rejected
        errors = call("counterexamples", tx=tx)["items"]
        rule = next(e for e in errors if e["obligation"] == GROUP_RULE)
        assert rule["status"] == "unknown"
        assert rule["details"]["counterexample"]["abstract"]
        blocked = call("verify", tx=tx, id=MAIN_RULE, error=True)["results"][0]
        assert blocked["status"] == "unsupported"
        empirical = next(e for e in errors if e["subject"] == MAIN and e["kind"] == "test")
        problem = empirical["details"]["output_mismatch"]
        assert problem["actual"] == 63 and problem["expected"] == 61
        call(
            "mutate",
            tx=tx,
            id=GROUP,
            if_revision=patch["revision"],
            edits=[{"path": wrong, "body": 61}],
        )
        repaired = call("commit", tx=tx)
        assert repaired["stats"]["query_executions"] == 0
        assert repaired["snapshot"] == report["snapshot"]


def run(binary, extended):
    cli = binary / "graphc"
    rng = random.Random(6108)
    sizes = [0, 1, 2, 3, 4, 5, 63, 64, 65, 255, 256, 257, 4095, 4096, 4097, 65536, 255997]
    if extended:
        sizes.extend([MAX_INPUT - 2, MAX_INPUT - 1, MAX_INPUT])
    comparisons = 0
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        db = root / "base64.sqlite"
        script = Path(__file__).resolve().parents[2] / "examples" / "base64_filter.py"
        report = json.loads(command(sys.executable, script, "--bin", binary, "--db", db))
        assert report["sample"] == "R3JhcGhD" and report["tests"] == 10
        assert report["release_checks"] == 16 and report["warm_queries"] == 0
        check_mcp(binary / "graph-mcp", db)
        for optimization in (0, 2):
            options = ["-O2"] if optimization else []
            standalone = root / f"encode-{optimization}"
            cmd = [cli, "build", db, *options, *SOLVER, "--policy", "release", "--exe", standalone]
            published = json.loads(command(*cmd))
            assert published["ok"] and published["units"] == 3
            if optimization:
                assert published["stats"]["query_executions"] == 0
            run = [cli, "run", db, *options, "--stdin", "--stdout", "--timeout-ms", "20000"]
            for size in sizes:
                data = rng.randbytes(size)
                expected = base64.b64encode(data)
                assert command(*run, data=data) == expected
                assert native(standalone, raw=True, data=data) == expected
                comparisons += 2
            too_large = b"\0" * (MAX_INPUT + 1)
            assert json.loads(command(*run, data=too_large, status=1))["error"] == "assertion"
            assert json.loads(native(standalone, status=2, data=too_large))["error"] == "assertion"
        cached = json.loads(
            command(cli, "verify", db, "-O2", *SOLVER, "--policy", "release", "--verbose")
        )
        fresh = json.loads(
            command(
                cli, "verify", db, "-O2", *SOLVER, "--policy", "release", "--verbose", "--no-cache"
            )
        )
        assert fresh["stats"]["query_reused"] == 0 and cached["stats"]["query_executions"] == 0
        assert cached["results"] == fresh["results"] and fresh["ok"]
        print(
            json.dumps(
                {
                    "snapshot": report["snapshot"],
                    "checks": report["release_checks"],
                    "oracle_comparisons": comparisons,
                    "max_bytes": max(sizes),
                }
            )
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    run(args.bin, args.extended)
