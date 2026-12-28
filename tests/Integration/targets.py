"""Exercise cross-target CLI and MCP selection, evidence isolation and reuse."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import ARG, Client, function

cli, mcp = map(Path, sys.argv[1:])


def run(*words, payload="", status=0):
    proc = subprocess.run(
        [cli, *words], check=False, input=payload, text=True, capture_output=True, timeout=60
    )
    assert proc.returncode == status, (words, proc.stdout[:800], proc.stderr[:800])
    assert not (proc.stdout if status == 1 else proc.stderr)
    return json.loads(proc.stderr if status == 1 else proc.stdout)


def files(directory):
    return {p.name: p.read_bytes() for p in directory.iterdir()}


def check_scoped_units(db):
    leaf = "98000000-0000-4000-8000-000000000001"
    unrelated = "98000000-0000-4000-8000-000000000003"
    left = "98000000-0000-4000-8000-000000000013"
    right = "98000000-0000-4000-8000-000000000017"
    root = "98000000-0000-4000-8000-000000000023"
    bodies = {
        leaf: ["add", ARG, 1],
        unrelated: ["add", ARG, 2],
        left: ["call", leaf, ARG],
        right: ["call", leaf, ARG],
        root: ["add", ["call", left, ARG], ["call", right, ARG]],
    }
    with Client(mcp, db, "--structured-only") as agent:
        tx = agent.call("begin")["tx"]
        changes = [
            {"op": "graph.create", "args": {"kind": "function", "id": node, "payload": function(body)}}
            for node, body in bodies.items()
        ]
        agent.call("batch", tx=tx, changes=changes)
        assert agent.call("commit", tx=tx)["ok"]
    for flags in ([], ["--no-cache"]):
        with Client(mcp, db, "--structured-only", *flags) as agent:
            first = agent.call("compile", id=root, limit=2)
            assert first["total"] == 4 and [row["id"] for row in first["items"]] == [leaf, left]
            second = agent.call("compile", id=root, limit=2, offset=first["next"])
            assert [row["id"] for row in second["items"]] == [right, root]
            assert "next" not in second


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "targets.sqlite"
    check_scoped_units(root / "scoped-units.sqlite")
    info = run("version")
    native = info["target"]
    targets = info["targets"]
    assert native in targets and len(set(targets)) == 5
    assert run("build", "--help")["targets"] == targets
    assert run("tools", "graph.compile")["inputSchema"]["properties"]["triple"]["enum"] == targets
    assert run("describe", "graph.execute") == run("tools", "graph.execute")
    assert run("describe", "--help")["usage"] == "graphc describe TOPIC|graph.METHOD|stdlib.METHOD"
    assert run("describe", "graph.does_not_exist", status=1)["error"] == "operation"
    assert run("describe", "does_not_exist", status=1)["error"] == "topic"
    unknown = "x86_64-pc-linux-gnu-extra"
    for extra in [[], ["--no-cache"], [""], [native, "--target", native]]:
        assert run("build", db, "--target", *extra, status=1)["error"] == "usage"
    assert run("verify", db, "--target", unknown, status=1)["error"] == "target"
    assert not db.exists()

    program = json.loads((examples / "release.json").read_text())
    fn, caller, test, *_ = [change["args"]["id"] for change in program["changes"]]
    program["changes"] += json.loads((examples / "release-api.json").read_text())["changes"]
    cold = run(
        "apply",
        db,
        "-O2",
        "--policy",
        "release",
        "--allow-spec-changes",
        payload=json.dumps(program),
    )
    assert cold["ok"] and cold["stats"]["test_executions"] == 2
    key = root / "worker"
    run("cache", "keygen", key)
    with Client(mcp, db, "-O2", "--structured-only") as agent:
        call = agent.call
        assert call("describe", topic="policy")["targets"] == targets
        assert run("describe", "overview") == call("describe", topic="overview")
        assert call("compile", triple=unknown, error=True)["error"] == "target"
        assert (
            call("execute", entry="twice", args=[40], triple=native, error=True)["error"] == "field"
        )
        assert call("verify", triple=native, error=True)["error"] == "field"
        mlir = call("compile", id=fn, emit="mlir")
        assert mlir["target"] == native and mlir["stats"]["query_executions"] == 0
        artifacts = set()
        for triple in targets:
            choice = ["--target", triple, "-O2"]
            directory = root / triple
            before = call("explain", id=caller, triple=triple, verbose=True)
            assert before["environment"]["triple"] == triple
            assert before["cache_status"] == ("current" if triple == native else "absent")
            built = run("build", db, *choice, "--out", directory, "--jobs", "2", "--verbose")
            assert built["target"] == triple and built["snapshot"] == cold["snapshot"]
            assert built["artifact"] not in artifacts
            artifacts.add(built["artifact"])
            actual = {
                k: v["executed"] for k, v in built["stats"]["queries"].items() if v["executed"]
            }
            assert actual == ({} if native == triple else {"compile": 2, "llvm_ir": 2}), actual
            expected = files(directory)
            header, *rows = map(json.loads, expected["manifest.jsonl"].splitlines())
            assert header["digest"] == built["artifact"]
            assert header["target"]["triple"] == triple and header["target"]["optimization"] == 2
            assert (
                header["target"]["layout"]
                and header["public_interface"] == built["public_interface"]
            )
            assert [row["id"] for row in rows] == [fn, caller]
            # Both the whole-program catalog and direct selected queries stay target-scoped.
            cached = run("build", db, "-O2", "--target", triple)
            assert (
                cached["artifact"] == built["artifact"] and cached["stats"]["query_executions"] == 0
            )
            scoped = call("compile", entry="twice", triple=triple)
            assert scoped["stats"]["query_executions"] == 0 and scoped["target"] == triple
            assert [r["object"] for r in scoped["items"]] == [row["object"] for row in rows]
            inspection = call("explain", id=caller, triple=triple)
            assert (
                inspection["cache_status"] == "current"
                and inspection["output"] == rows[1]["object"]
            )
            ir = call("compile", id=fn, emit="llvm_ir", triple=triple)
            assert f'target triple = "{triple}"' in ir["ir"] and ir["target"] == triple
            assert call("compile", id=fn, emit="mlir", triple=triple)["digest"] == mlir["digest"]
            fresh = root / ("fresh-" + triple)
            rebuilt = run("build", db, *choice, "--no-cache", "--out", fresh)
            assert rebuilt["stats"]["query_reused"] == 0 and files(fresh) == expected
            if native == triple:
                continue
            blocked = root / "denied"
            for op, extra in [("run", ["--", "40"]), ("build", ["--exe", blocked])]:
                assert run(op, db, *choice, *extra, status=1)["error"] == "target"
            report = run("build", db, *choice, "--out", blocked, "--policy", "release", status=2)
            assert not report["ok"] and report["triple"] == triple
            for field in (
                "solver_checks",
                "test_executions",
                "compilation_executions",
                "jit_links",
            ):
                assert report["stats"][field] == 0
            assert len(report["results"]) == 2
            for row in report["results"]:
                assert row["kind"] == "test" and row["status"] == "unsupported"
                assert not row["reusable"] and row["details"]["diagnostic"]["error"] == "target"
            assert call("explain", id=test, triple=triple)["cache_status"] == "absent"
            denied = run(
                "cache",
                "export",
                db,
                blocked,
                "--sign",
                key,
                *choice,
                "--policy",
                "release",
                status=2,
            )
            assert not denied["ok"] and not blocked.exists()
            signed = run("cache", "export", db, root / ("cas-" + triple), "--sign", key, *choice)
            assert signed["target"] == triple and signed["records"] == 11
        # A foreign compilation cannot change the session's execution target.
        assert call("execute", entry="twice", args=[40])["result"] == 42
        assert call("verify", policy="release")["stats"]["query_executions"] == 0

    # Contracts are target-independent. With no tests, a target-specific
    # reproduction policy can compare both separately generated objects.
    source = root / "pure.sqlite"
    program["changes"] = [c for c in program["changes"] if c["op"] != "graph.add_test"]
    run("apply", source, "--allow-spec-changes", payload=json.dumps(program))
    policy = root / "proofs.json"
    policy.write_text(
        json.dumps(
            {
                "format": "graphc.policy/1",
                "require": ["reproducible_artifact", "contracts_verified"],
            }
        )
    )
    for triple in targets:
        options = ["--target", triple, "--policy-file", policy]
        checked = run("verify", source, *options)
        assert checked["triple"] == triple and checked["reproducible_artifacts"] == 2
        assert (
            checked["stats"]["solver_checks"] == 0
            and checked["stats"]["compilation_executions"] == 4
        )
        again = run("build", source, *options, "--out", root / ("reviewed-" + triple))
        assert again["stats"]["query_executions"] == 0

print(json.dumps({"host": native, "targets": targets, "identical_to_fresh": True}))
