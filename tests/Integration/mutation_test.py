"""Exercise mutation detection and generated regressions through CLI and MCP."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

from semantic_library import ARG, Client, function, uid, unit

ROOT = uid("sign")
BODY = ["if", ["ge", ARG, 0], 5, 7]
REQUEST = {"path": "/1", "generate": True}


def command(cli, *args, data):
    result = subprocess.run([cli, *args], input=json.dumps(data), text=True,
                            capture_output=True, timeout=90)
    assert result.returncode == 0, (result.stdout, result.stderr)
    return json.loads(result.stdout)


def run(folder, db):
    cli, mcp = folder / "graphc", folder / "graph-mcp"
    original = command(cli, "apply", db, data={"changes": [
        function("sign", BODY),
        function("caller", ["call", ROOT, ARG]),
        unit("caller", 1, 5),
    ]})
    automatic = next(row for row in original["mutation_testing"]["subjects"] if row["id"] == ROOT)
    assert automatic["counts"]["killed"] > 0 and automatic["changes"], automatic
    skipped = command(cli, "verify", db, "--no-mutation-testing", data={})
    assert "mutation_testing" not in skipped
    checked = command(cli, "verify", db, data={})
    assert checked["mutation_testing"]["subjects"]
    args = {"id": ROOT, "request": REQUEST, "verbose": True}
    first = command(cli, "call", db, "graph.mutation_test", data=args)
    assert first["ok"] and first["baseline_tests"] == 1, first
    assert first["counts"]["killed"] > 0 and first["counts"]["survived"] > 0, first
    assert first["generated_kills"] >= len(first["changes"]) > 0, first
    assert any(item.get("test") == uid("caller/test") for item in first["items"])
    assert all(change["op"] == "graph.create" and change["args"]["kind"] == "test"
               for change in first["changes"])
    assert any(change["args"]["payload"]["args"] == [0] for change in first["changes"]), first
    assert first["stats"]["test_executions"] > 0
    assert not first["staged"]

    warm = command(cli, "call", db, "graph.mutation_test", data=args)
    fresh = command(cli, "call", db, "graph.mutation_test", "--no-cache", data=args)
    for key in ("counts", "items", "changes", "generated_kills"):
        assert first[key] == fresh[key] == warm[key], key
    assert warm["stats"]["test_executions"] == 0, warm
    assert warm["equivalence_stats"]["solver_checks"] == 0, warm
    assert fresh["stats"]["test_executions"] > 0
    assert fresh["equivalence_stats"]["solver_checks"] > 0

    with Client(mcp, db, "--structured-only") as agent:
        call = agent.call
        schema = next(tool["inputSchema"] for tool in agent.rpc("tools/list", {})["tools"]
                      if tool["name"] == "graph.mutation_test")
        assert schema["properties"]["stage"]["type"] == "boolean"
        assert "mutation_test" in call("describe", topic="test")
        assert call("query", id=ROOT)["revision"] == first["revision"]
        assert call("history")["head"] == original["committed"]
        assert call("mutation_test", id=ROOT, stage=True, error=True)["error"] == "field"
        scoped = call("verify", id=ROOT)
        assert [row["id"] for row in scoped["mutation_testing"]["subjects"]] == [ROOT]
        assert "mutation_testing" not in call("verify", id=ROOT, mutation_testing=False)

        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[function("new", ["add", ARG, 1])])
        draft = call("verify", tx=tx)
        assert [row["id"] for row in draft["mutation_testing"]["subjects"]] == [uid("new")]
        assert "mutation_testing" not in call("commit", tx=tx, mutation_testing=False)

        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[function(f"scope{i}", ["add", ARG, 1]) for i in range(5)])
        summary = call("verify", tx=tx)["mutation_testing"]
        assert len(summary["subjects"]) == 4 and summary["remaining"] == 1
        call("abort", tx=tx)

        partition = call("mutation_test", id=ROOT, request={"path": "/1", "candidates": 1})
        assert partition["next_offset"] == 1 and not partition["changes"]
        next_page = call("mutation_test", id=ROOT, request={"path": "/1", "offset": 1})
        assert partition["items"] + next_page["items"] == call(
            "mutation_test", id=ROOT, request={"path": "/1"})["items"]
        restricted = call("mutation_test", id=ROOT,
                          request={**REQUEST, "offset": 2, "candidates": 1,
                                   "requires": ["gt", ARG, 0]})
        assert restricted["counts"]["equivalent"] == 1 and not restricted["changes"], restricted

        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[unit("sign", 0, 7)])
        bad = call("mutation_test", id=ROOT, tx=tx, stage=True, error=True)
        assert bad["status"] == "baseline_failed" and bad["baseline_failure"]["status"] == "failed"
        assert not bad["changes"] and not bad["staged"]
        call("abort", tx=tx)

        tx = call("begin")["tx"]
        comparison = call("mutation_test", id=ROOT, tx=tx, stage=True, request={"path": "/1"})
        assert comparison["staged"] and comparison["changes"] == first["changes"]
        assert call("query", tx=tx, id=ROOT)["revision"] == first["revision"]
        assert call("verify", tx=tx)["ok"]
        assert call("commit", tx=tx)["ok"]
        expanded = call("mutation_test", id=ROOT, request=REQUEST)
        assert expanded["counts"]["killed"] >= first["counts"]["killed"] + first["generated_kills"]
        assert not expanded["changes"], expanded

    with Client(mcp, db, "--structured-only", "--no-mutation-testing") as agent:
        assert "mutation_testing" not in agent.call("verify", id=ROOT)
        assert agent.call("mutation_test", id=ROOT)["items"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve(), Path(work) / "mutation.sqlite")
