"""Persist binary inputs and expected outputs with exact, shareable evidence."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import Client
from components import export

program = json.loads((examples / "adler32.json").read_text())
checksum = program["changes"][0]["args"]["id"]
echo, library, sample, first, second = [f"59000000-0000-4000-8000-{i:012d}" for i in range(1, 6)]
limit = 16 * 1024**2
chunk = 256 * 1024
spec = "--allow-spec-changes"
options = ["-O2", "--timeout-ms", "30000"]
mcp_options = [*options, "--structured-only"]


def seed(mcp, db, raw):
    with Client(mcp, db, *mcp_options, spec) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, **program)
        call(
            "create",
            tx=tx,
            kind="function",
            id=echo,
            name="echo",
            payload={
                "interface": {"params": [], "result": "i64"},
                "effects": ["input", "output"],
                "body": ["fold", limit, ["input_length"], 0, ["emit", ["byte", ["local", 1]]]],
            },
        )
        export(call, tx, library, "echo", echo, default=True)
        call("commit", tx=tx)
        call("compile")
        key = agent.upload(raw)
        ref = {"fixture": sample, "digest": key}

        # Resolution follows the draft. An interrupted or colliding creation
        # must publish neither the descriptor nor a prefix of its parts.
        tx = call("begin")["tx"]
        staged = call("fixture", tx=tx, id=sample, name="binary", input_digest=key)
        assert staged["kind"] == "constant" and staged["bytes"] == len(raw)
        assert staged["reference"] == ref and staged["chunks"] == (len(raw) + chunk - 1) // chunk
        parts = call("dependencies", tx=tx, id=sample, limit=100)["items"]
        assert len(parts) == staged["chunks"] and all(p["via"] == "resources" for p in parts)
        assert (
            call("execute", id=checksum, args=[], input=ref, error=True)["error"] == "missing_node"
        )
        call("abort", tx=tx)
        conflict = call("begin")["tx"]
        call("create", tx=conflict, id=parts[-1]["id"], kind="constant", payload={})
        blocked = call("fixture", tx=conflict, id=sample, input_digest=key, error=True)
        assert blocked["error"] == "exists" and blocked["node"] == parts[-1]["id"]
        assert call("search", tx=conflict, kind="constant")["total"] == 1
        call("abort", tx=conflict)

        tx = call("begin")["tx"]
        assert call("fixture", tx=tx, id=sample, input_digest=key)["revision"] == staged["revision"]
        assert call("query", tx=tx, id=sample, fields=["resources"])["resources"] == {
            "bytes": len(raw),
            "digest": key,
        }
        stale = {**ref, "digest": "0" * 64}
        denied = call(
            "add_test", tx=tx, subject=checksum, input=stale, args=[], expected=0, error=True
        )
        assert denied["error"] == "fixture_digest"
        changes = [
            {
                "op": "graph.add_test",
                "args": {
                    "id": first,
                    "subject": checksum,
                    "args": [],
                    "input": ref,
                    "expected": zlib.adler32(raw),
                },
            },
            {
                "op": "graph.add_test",
                "args": {
                    "id": second,
                    "subject": echo,
                    "args": [],
                    "input": ref,
                    "expected_output": ref,
                    "expected": raw[-1],
                },
            },
        ]
        call("batch", tx=tx, changes=changes)
        edges = call("dependencies", tx=tx, id=second)["items"]
        assert {e["id"]: e["via"] for e in edges} == {sample: "resources", echo: "implementation"}
        assert {e["id"] for e in call("impact", tx=tx, id=parts[0]["id"])["items"]} == {
            sample,
            first,
            second,
        }
        report = call("verify", tx=tx, verbose=True)
        assert report["stats"]["test_executions"] == 2
        assert report["stats"]["compilation_executions"] == 0
        assert report["stats"]["queries"]["fixture"]["executed"] == 1
        pins = call("query", tx=tx, id=second, fields=["expected_output", "input"])
        assert pins["expected_output"] == pins["input"] == ref
        assert call("commit", tx=tx)["stats"]["query_executions"] == 0
        return ref, parts[0]["id"], pins["revision"]


def verify(mcp, db, raw, ref, part):
    with Client(mcp, db, *mcp_options) as agent:
        call = agent.call
        result = call("verify", verbose=True, policy="tested")
        assert result["stats"]["query_executions"] == 0
        assert result["stats"]["queries"]["fixture"]["blob_reads"] == 0
        explanation = call("explain", id=second, verbose=True)
        assert all(q["blob_reads"] == 0 for q in explanation["stats"]["queries"].values())
        refs = explanation["items"]
        evidence = call("evidence", id=second, verbose=True)
        metrics = evidence["stats"]["queries"]
        assert evidence["items"][0]["status"] == "passed"
        assert metrics["run_test"]["blob_reads"] == 1
        assert metrics["fixture"]["fingerprint_hits"] == 1
        assert metrics["fixture"]["blob_reads"] == 0
        assert any(row["id"] == sample and row["query"] == "fixture" for row in refs)
        assert call("explain", id=sample)["cache_status"] == "current"
        observed = call("execute", id=checksum, args=[], input=ref)
        assert observed["result"] == zlib.adler32(raw)
        assert observed["stats"]["compilation_executions"] == 0
        assert observed["input"]["digest"] == ref["digest"]
        assert (
            call("execute", id=checksum, args=[], input_digest=ref["digest"], error=True)["error"]
            == "input"
        )
        for bad in [{"fixture": sample}, {**ref, "hex": "00"}, {**ref, "digest": "0" * 64}]:
            assert call("execute", id=checksum, args=[], input=bad, error=True)["error"] in (
                "fixture",
                "fixture_digest",
            )
        tx = call("begin")["tx"]
        for node in [part, sample]:
            assert call("mutate", tx=tx, id=node, payload={}, error=True)["error"] == "protected"
        label = call("mutate", tx=tx, id=sample, name="renamed")
        assert label["name"] == "renamed"
        assert call("commit", tx=tx)["stats"]["query_executions"] == 0
        tx = call("begin")["tx"]
        empty = call("fixture", tx=tx, input_digest=agent.upload(b""))
        assert empty["chunks"] == 0
        wrong = call(
            "add_test",
            tx=tx,
            subject=echo,
            args=[],
            input=ref,
            expected_output=empty["reference"],
            expected=raw[-1],
        )
        failure = call("verify", tx=tx, id=wrong["id"], error=True)["results"][0]
        assert failure["details"]["output_mismatch"] == {
            "offset": 0,
            "expected": None,
            "actual": raw[0],
        }
        call("abort", tx=tx)

    # A protected editor can stage new data, but cannot reuse a pass
    # after changing only the bytes behind an unchanged test and descriptor.
    with Client(mcp, db, *mcp_options, spec) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        payload = call("query", id=part, fields=["payload"])["payload"]
        old = payload["resources"]["hex"]
        payload["resources"]["hex"] = ("01" if old.startswith("00") else "00") + old[2:]
        call("mutate", tx=tx, id=part, payload=payload)
        assert call("explain", tx=tx, id=sample)["cache_status"] == "stale"
        failed = call("commit", tx=tx, error=True)
        assert failed["stats"]["test_executions"] == 0
        assert failed["stats"]["compilation_executions"] == 0
        assert {d["error"] for d in failed["diagnostics"]} == {"fixture_digest"}
        call("abort", tx=tx)
        assert call("verify")["stats"]["query_executions"] == 0


def exchange(cli, root, db, pin, size):
    def command(*words):
        proc = subprocess.run(
            [cli, *words], input="", text=True, capture_output=True, check=False, timeout=180
        )
        assert proc.returncode == 0, (words, proc.stdout[:800], proc.stderr[:800])
        return json.loads(proc.stdout)

    dest = root / "consumer.sqlite"
    archive = root / "library.gcs"
    key = root / "worker"
    cas = root / "cas"
    policy = root / "policy.json"
    policy.write_text(
        json.dumps(
            {"format": "graphc.policy/1", "require": ["unit_tests_passed"], "pins": {second: pin}}
        )
    )
    gate = ["--policy-file", policy, *options]
    selected = ["--module", library]
    graph = command("snapshot", "export", db, archive, *selected)
    assert graph["nodes"] == 4 + (size + chunk - 1) // chunk
    worker = command("cache", "keygen", key)["worker"]
    evidence = command("cache", "export", db, cas, "--sign", key, *selected, *gate)
    assert evidence["snapshot"] == graph["snapshot"] and evidence["records"] == 7
    receipt = command("cache", "import", dest, cas, evidence["manifest"], "--trust", worker)
    assert receipt["inserted"] == 7
    received = command(
        "snapshot", "import", dest, archive, "--compose", spec, "--expect", graph["archive"], *gate
    )
    assert received["snapshot"] == graph["snapshot"] and received["stats"]["query_executions"] == 0
    source = command("call", dest, "graph.explain", "--args", json.dumps({"id": sample}))
    assert source["origin"] == "worker" and source["worker"] == worker
    warm = command("verify", dest, *gate, "--verbose")
    assert warm["stats"]["query_executions"] == 0
    # All bytes must survive loss of the disposable query cache.
    command("cache", "clear", dest, "--all")
    cold = command("verify", dest, *gate, "--verbose")
    fresh = command("verify", dest, *gate, "--verbose", "--no-cache")
    for result in [cold, fresh]:
        assert result["stats"]["test_executions"] == 1
        assert result["stats"]["queries"]["fixture"]["executed"] == 1, result["stats"]["queries"][
            "fixture"
        ]
        assert result["results"] == warm["results"]
    print(
        json.dumps(
            {
                "fixture_bytes": size,
                "component_nodes": graph["nodes"],
                "records": receipt["inserted"],
                "import_queries": 0,
                "agrees_with_fresh": True,
            }
        )
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        db = root / "fixtures.sqlite"
        mcp = args.bin / "graph-mcp"
        raw = random.Random(11609).randbytes(limit if args.extended else chunk + 3)
        reference, part, pin = seed(mcp, db, raw)
        verify(mcp, db, raw, reference, part)
        exchange(args.bin / "graphc", root, db, pin, len(raw))
