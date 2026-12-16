"""Resolve one shared descriptor consistently in the agent, verifier, JIT, C ABI and cache."""

import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, mcp, examples, cc = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client

policy = ["--policy", "release", "-O2"]
program = json.loads((examples / "points.json").read_text())
point = {"record": {"x": "i64", "y": "i64"}}
expanded = {"record": {"x": "i64", "y": "i64", "z": "i64"}}


def run(*words):
    p = subprocess.run([cli, *words], capture_output=True, text=True, timeout=90, check=False)
    assert p.returncode == 0, (words, p.stdout[:1200], p.stderr[:1200])
    return json.loads(p.stdout)


def wrap(value):
    return (value + 2**63) % 2**64 - 2**63


def exercise(db):
    rng = random.Random(5113)
    coords = [(40, 12), (2**63 - 1, -(2**63))]
    coords.extend((rng.getrandbits(64), rng.getrandbits(64)) for _ in range(120))
    inputs = [[{"x": wrap(x), "y": wrap(y)}] for x, y in coords]
    expected = [{"x": wrap(x + 2), "y": wrap(y - 1)} for x, y in coords]
    with Client(mcp, db, *policy, "--structured-only") as agent:
        call = agent.call
        assert call("describe", topic="layout")["change"]["args"]["payload"]["layout"] == point
        tx = call("begin")["tx"]
        plan = call("preview", tx=tx, changes=program["changes"][::-1])
        ids = plan["refs"]
        assert call("stage_review", tx=tx, review=plan["review"])["snapshot"] == plan["snapshot"]
        ref = {"ref": ids["point"]}
        shape = call("query", id=ids["point"], tx=tx, fields=["layout"])
        assert shape["layout"] == point
        fields = ["body", "interface", "resolved_interface", "dependencies"]
        query = call("query", id=ids["shift"], tx=tx, fields=fields)
        assert query["body"][3][1] == ref
        assert query["interface"] == {"params": [ref], "result": ref}
        assert query["resolved_interface"] == {"params": [point], "result": point}
        assert len(query["dependencies"]) == 2
        assert {"kind": "layout", "target": ids["point"]} in query["dependencies"]
        assert call("verify", tx=tx, id=ids["point"])["checked"] == 1
        assert call("explain", tx=tx, id=ids["point"])["query"] == "type_layout"
        passed = call("verify", tx=tx, verbose=True)
        assert passed["checked"] == 3 and passed["reproducible_artifacts"] == 2
        assert sum(row["status"] == "proven" for row in passed["results"]) == 2
        assert call("execute", tx=tx, id=ids["shift"], inputs=inputs)["results"] == expected
        assert call("commit", tx=tx)["stats"]["query_executions"] == 0
        edit = {
            "op": "graph.mutate",
            "args": {"id": "$point", "payload": {"format": "graphc.type/1", "layout": expanded}},
        }
        assert call("preview", changes=[edit], refs=ids, error=True)["error"] == "protected"
    with Client(mcp, db, *policy, "--allow-spec-changes") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        plan = call("preview", tx=tx, refs=ids, changes=[edit])
        assert plan["impact"]["compile_candidates"] == plan["impact"]["objects"]["stale"] == 2
        assert plan["impact"]["evidence_invalidated"] == {"test": 2, "contract": 2, "proof": 0}
        readers = {item["id"] for item in plan["items"] if "shared_layout" in item["changes"]}
        assert readers == {ids["shift"], ids["translate"]}
        call("stage_review", tx=tx, review=plan["review"])
        changed = call("query", id=ids["shift"], tx=tx, fields=["resolved_interface"])
        assert changed["revision"] == query["revision"]
        assert changed["resolved_interface"]["result"] == expanded
        rejected = call("commit", tx=tx, error=True)
        assert not rejected["ok"] and "committed" not in rejected
        assert any(d["error"] == "type" for d in rejected["diagnostics"])
        call("abort", tx=tx)
        assert call("verify")["stats"]["query_executions"] == 0
    return ids, inputs, expected


def artifacts(root, db, ids, inputs, expected):
    out = root / "objects"
    exe = root / "shift"
    for flag, destination in [("--exe", exe), ("--out", out)]:
        build = run("build", db, *policy, "--entry", "shift", flag, destination)
        assert build["stats"]["query_executions"] == 0 and build["units"] == 2
    for args, result in zip(inputs[:6], expected[:6], strict=True):
        encoded = json.dumps(args[0])
        assert json.loads(native(exe, encoded)) == result
        assert run("run", db, "--entry", "shift", "-O2", "--", encoded)["result"] == result
    header, *units = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    by_id = {unit["id"]: unit for unit in units}
    shift = by_id[ids["shift"]]
    assert shift["interface"] == {"params": [point], "result": point}
    assert shift["c_result"] == shift["c_params"][0] == by_id[ids["translate"]]["c_params"][1]
    client = out / "client.c"
    client.write_text(
        f"""#include "graphc.h"
#include <stdio.h>
int main(void) {{
  {shift["c_result"]} p = {{ .f_x = 40, .f_y = 12 }};
  {shift["c_result"]} q = {shift["c_function"]}(p);
  printf("%lld,%lld\\n", (long long)q.f_x, (long long)q.f_y);
  return 0;
}}
"""
    )
    app = root / "linked"
    objects = [out / u["file"] for u in units]
    subprocess.run(
        [
            cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            client,
            out / header["guards"],
            *objects,
            "-o",
            app,
        ],
        check=True,
        timeout=45,
    )
    assert native(app) == "42,11"


def exchange(root, db, ids):
    key, cas, bundle, other = (root / n for n in ("key", "cache", "program.gcs", "reader.sqlite"))
    worker = run("cache", "keygen", key)["worker"]
    source = run("snapshot", "export", db, bundle)
    signed = run("cache", "export", db, cas, "--sign", key, *policy)
    assert signed["records"] == 15
    run("cache", "import", other, cas, signed["manifest"], "--trust", worker)
    warm = run("snapshot", "import", other, bundle, *policy)
    assert warm["snapshot"] == source["snapshot"] and warm["stats"]["query_executions"] == 0
    seen = run("call", other, "graph.explain", "--args", json.dumps({"id": ids["point"]}))
    assert seen["query"] == "type_layout" and seen["cache_status"] == "current"
    cached = run("verify", other, *policy, "--verbose")
    fresh = run("verify", other, *policy, "--verbose", "--no-cache")
    assert cached["stats"]["query_executions"] == 0 and fresh["stats"]["query_reused"] == 0
    assert fresh["results"] == cached["results"]


def linked(db):
    with Client(mcp, db, "--structured-only", "--allow-spec-changes") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        layout = call("describe", topic="layout")
        segment = layout["composite"]
        segment["args"]["id"] = "$line"
        segment["args"]["payload"]["layout"]["array"]["ref"] = "$point"
        start = layout["change"]
        start["args"]["id"] = "$point"
        plan = call("preview", tx=tx, changes=[segment, start])
        call("stage_review", tx=tx, review=plan["review"])
        line, p = (plan["refs"][name] for name in ("line", "point"))

        def check(shape):
            fields = ["layout", "resolved_layout", "dependencies"]
            found = call("query", id=line, fields=fields, tx=tx)
            assert found["layout"] == {"array": {"ref": p}, "length": 2}
            assert found["resolved_layout"] == {"array": shape, "length": 2}
            assert found["dependencies"] == [{"kind": "layout", "target": p}]

        check(point)
        bad = {"format": "graphc.type/2", "layout": {"array": {"ref": line}, "length": 1}}
        assert call("mutate", id=p, tx=tx, payload=bad, error=True)["error"] == "type"
        check(point)
        call("mutate", id=p, tx=tx, payload={"format": "graphc.type/1", "layout": expanded})
        check(expanded)
        assert call("verify", tx=tx)["checked"] == 2
        call("abort", tx=tx)


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    linked(root / "linked.sqlite")
    db = root / "original.sqlite"
    ids, inputs, expected = exercise(db)
    artifacts(root, db, ids, inputs, expected)
    exchange(root, db, ids)
