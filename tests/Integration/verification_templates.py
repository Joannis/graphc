"""Exercise native test template isolation through normal CLI and MCP tools."""

import argparse
import concurrent.futures
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client


def id_for(number):
    return f"98000000-0000-4000-8000-{number:012d}"


def function(number, payload):
    return {"op": "graph.create", "args": {"kind": "function", "id": id_for(number), "payload": payload}}


def case(number, argument, input_bytes, expected=None):
    test = {"id": id_for(number), "subject": id_for(2), "args": [argument], "expected": argument,
            "input": {"hex": input_bytes.hex()},
            "expected_output": {"hex": (input_bytes if expected is None else expected).hex()}}
    return {"op": "graph.add_test", "args": test}


def verify(cli, db, *flags):
    result = subprocess.run([cli, "verify", db, "--no-mutation-testing", *flags],
                            capture_output=True, timeout=30)
    assert result.returncode == 0, (result.stdout, result.stderr)
    return json.loads(result.stdout)


def test(cli, mcp, root):
    db = root / "templates.sqlite"
    helper = {"interface": {"params": ["i64"], "result": "i64"}, "effects": [], "body": ["arg", 0]}
    copy = {"interface": {"params": ["i64"], "result": "i64"},
            "effects": ["input", "memory", "output"],
            "body": ["assert", ["ge", ["arg", 0], 0],
                     ["let", ["emit_bytes", ["input_view"]], ["call", id_for(1), ["arg", 0]]]]}
    rows = [b"\0\xff", b"", b"x", bytes(range(256)) * 16] * 6
    changes = [function(1, helper), function(2, copy)] + [
        case(100 + index, index, row) for index, row in enumerate(rows)]
    flags = ("--allow-spec-changes", "--no-mutation-testing", "--structured-only", "--jobs", "1")
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=changes)
        commit = call("commit", tx=tx)
        stats = commit["stats"]
        assert stats["test_executions"] == stats["test_cases"] == len(rows), stats
        fallback = stats["test_template_startup_failures"]
        assert 1 <= stats["jit_links"] <= 1 + 2 * fallback, stats
        assert stats["test_template_hits"] >= len(rows) - 1 - 2 * fallback, stats
        assert stats["test_activations"] == len(rows), stats
        assert stats["test_worker_processes"] == len(rows) + fallback, stats
        assert stats["test_fixture_bytes"] == sum(map(len, rows)), stats
        warm = call("verify")
        assert warm["ok"] and warm["stats"]["test_reused"] == len(rows)
        assert warm["stats"]["test_executions"] == warm["stats"]["jit_links"] == 0
        stronger = call("verify", policy="tested", error=True)
        assert stronger["stats"]["test_executions"] == stronger["stats"]["jit_links"] == 0
        assert any(row["error"] == "missing_test" for row in stronger["diagnostics"])
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[case(150, 100, b"new")])
        one = call("commit", tx=tx)["stats"]
        assert one["test_executions"] == one["test_activations"] == 1, one
        assert one["jit_links"] == 1 + one["test_template_startup_failures"], one
        assert one["test_reused"] == len(rows), one
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=id_for(1), payload={**helper, "body": ["add", ["arg", 0], 0]})
        edited = call("commit", tx=tx)["stats"]
        assert edited["test_executions"] == edited["test_activations"] == len(rows) + 1, edited
        assert 1 <= edited["jit_links"] <= 1 + 2 * edited["test_template_startup_failures"], edited
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[case(151, 101, b"actual", b"wrong"), case(152, -1, b"guard"),
                                         case(153, 102, b"ok")])
        rejected = call("verify", tx=tx, error=True)
        observations = {item["obligation"]: item for item in rejected["results"]}
        failure = observations[id_for(151)]
        assert failure["status"] == "failed" and failure["details"]["output_mismatch"]["offset"] == 0
        assert observations[id_for(152)]["details"]["diagnostic"]["error"] == "assertion", rejected
        assert id_for(153) not in observations and rejected["stats"]["test_cases"] == 3, rejected
        stats = rejected["stats"]
        assert stats["test_executions"] == stats["test_activations"] == 3, stats
        assert 1 <= stats["jit_links"] <= 1 + 2 * stats["test_template_startup_failures"], stats
    warm = verify(cli, db)
    assert warm["stats"]["test_executions"] == 0
    with concurrent.futures.ThreadPoolExecutor(2) as workers:
        futures = [workers.submit(verify, cli, db, "--no-cache", "--jobs", "2") for _ in range(2)]
        for future in futures:
            fresh = future.result()
            assert fresh["ok"] and fresh["results"] == warm["results"], fresh
            assert fresh["stats"]["test_executions"] == len(rows) + 1, fresh["stats"]
            stats = fresh["stats"]
            assert stats["test_activations"] == len(rows) + 1, stats
            assert 0 < stats["jit_links"] <= 2 + 2 * stats["test_template_startup_failures"], stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        test(args.bin / "graphc", args.bin / "graph-mcp", Path(work))


if __name__ == "__main__":
    main()
