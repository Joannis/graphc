"""Exercise nested declarations and constants across MCP, signed packages and native code."""

import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, mcp, examples = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client

policy = ["--policy", "release", "-O2"]
program = json.loads((examples / "segments.json").read_text())
point = {"record": {"x": "i64", "y": "i64"}}
segment = {"record": {"start": point, "end": point}}


def command(*args):
    result = subprocess.run([cli, *args], capture_output=True, timeout=100, check=False)
    assert result.returncode == 0, (args, result.stderr[:800], result.stdout[:1500])
    return json.loads(result.stdout)


def wrap(value):
    return (value + 2**63) % 2**64 - 2**63


def exercise(db):
    rng = random.Random(1997)
    cases = [(9, 12), (-(2**63), 2**63 - 1), (-5, 0), (0, 0)]
    cases.extend((wrap(rng.getrandbits(64)), wrap(rng.getrandbits(64))) for _ in range(124))
    args = [[{"x": x, "y": y}] for x, y in cases]
    expected = [wrap(x * x + y * y) for x, y in cases]
    with Client(mcp, db, *policy, "--structured-only", "--allow-spec-changes") as session:
        call = session.call
        tx = call("begin")["tx"]
        # Every reference, including the module and the constant, points forward.
        plan = call("preview", tx=tx, changes=program["changes"][::-1])
        ids = plan["refs"]
        call("stage_review", tx=tx, review=plan["review"])
        fields = ["payload", "resolved_layout", "dependencies"]
        data = call("query", tx=tx, id=ids["zero"], fields=fields)
        assert data["resolved_layout"] == segment
        assert data["dependencies"] == [{"kind": "layout", "target": ids["segment"]}]
        assert data["payload"]["resources"]["type"] == {"ref": ids["segment"]}
        assert call("verify", id=ids["zero"], tx=tx)["checked"] == 1
        check = call("verify", tx=tx, module=ids["api"], verbose=True)
        assert check["ok"] and check["checked"] == 5
        assert sum(row["status"] == "proven" for row in check["results"]) == 2
        component = call("component", tx=tx, module=ids["api"])
        assert {row["id"] for row in component["items"]} == set(ids.values())
        observed = call("execute", tx=tx, entry="norm_squared", inputs=args)
        assert observed["results"] == expected
        published = call("commit", tx=tx)
        assert published["stats"]["query_executions"] == 0
        assert call("explain", id=ids["zero"])["query"] == "constant_value"

        tx = call("begin")["tx"]
        payload = data["payload"]
        start = payload["resources"]["value"]["start"]
        start["x"] = False
        rejected = call("mutate", tx=tx, id=ids["zero"], payload=payload, error=True)
        assert rejected["node"] == ids["zero"]
        assert call("query", tx=tx, id=ids["zero"])["revision"] == data["revision"]
        start["x"] = 1
        edits = [{"op": "graph.mutate", "args": {"id": ids["zero"], "payload": payload}}]
        plan = call("preview", tx=tx, changes=edits)
        rows = [r for r in plan["items"] if "compile" in r]
        assert len(rows) == 1 and rows[0]["id"] == ids["norm"]
        assert "constant_value" in rows[0]["changes"]
        assert plan["impact"]["evidence_invalidated"] == {"test": 1, "contract": 1, "proof": 0}
        call("stage_review", tx=tx, review=plan["review"])
        assert call("execute", tx=tx, entry="norm_squared", args=args[0])["result"] == 208
        bad = call("commit", tx=tx, error=True)
        assert not bad["ok"] and "committed" not in bad and bad["stats"]["test_executions"] == 1
        call("abort", tx=tx)
        assert call("verify")["stats"]["query_executions"] == 0
    return ids, args, expected


def exchange(root, db, ids, args, expected):
    key, cas, bundle, other = (root / n for n in ("key", "cache", "segment.gcs", "reader.sqlite"))
    scope = ["--module", ids["api"]]
    worker = command("cache", "keygen", key)["worker"]
    exported = command("snapshot", "export", db, bundle, *scope)
    signed = command("cache", "export", db, cas, "--sign", key, *scope, *policy)
    assert signed["records"] == 18
    command("cache", "import", other, cas, signed["manifest"], "--trust", worker)
    warm = command(
        "snapshot", "import", other, bundle, "--allow-spec-changes", "--compose", *policy
    )
    assert warm["snapshot"] == exported["snapshot"] and warm["stats"]["query_executions"] == 0
    with Client(mcp, other, *policy, "--structured-only") as session:
        call = session.call
        source = call("explain", id=ids["zero"])
        assert source["cache_status"] == "current" and source["origin"] == "worker"
        check = call("verify", verbose=True)
        assert check["stats"]["query_executions"] == 0
        assert call("execute", entry="norm_squared", inputs=args)["results"] == expected
    fresh = command("verify", other, "--no-cache", *policy, "--verbose")
    assert fresh["stats"]["query_reused"] == 0 and fresh["results"] == check["results"]
    executable = root / "norm"
    built = command("build", other, *policy, "--exe", executable)
    assert built["stats"]["query_executions"] == 0 and built["units"] == 2
    for case, result in zip(args[:8], expected[:8], strict=True):
        assert int(native(executable, json.dumps(case[0]))) == result


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "author.sqlite"
    exchange(root, db, *exercise(db))
