"""Generate checked success, failure and cleanup paths from dataflow requirements."""

import argparse
import copy
import json
import subprocess
import tempfile
from pathlib import Path

from native_bindings import Client, kv, program, run, save


def policy():
    start = {"kind": "DB", "state": "Open", "capacity": 1, "overflow": "reject"}
    use = {"kind": "DB", "from": "Open"}

    def operation(effect, **fields):
        return {"format": "graphc.operation/1", "effect": effect, **fields}

    return {
        "format": "graphc.obligations/1",
        "operations": {
            "sqlite.open": operation("lifecycle", start=start),
            "sqlite.put": operation("irreversible", use=use, must_check=True),
            "sqlite.get": operation("read", use=use),
            "sqlite.close": operation("lifecycle", use=use | {"finish": "close"}),
        },
    }


def request():
    handle = ["step", 0]
    key = ["literal", "i64", 7]
    return {
        "external": "native",
        "trust_external": True,
        "params": ["i64"],
        "output": {"ok": "i64", "error": "i64"},
        "evidence": ["unit"],
        "recovery": policy(),
        "steps": [
            {"args": [], "defer": {"error": 30}},
            {"args": [handle, key, ["arg", 0]], "error": 10},
            {"args": [handle, key], "error": 20},
        ],
    }


def run_checks(root, tools, cc):
    cli = tools / "graphc"
    kv.build(cli, cc, root)
    app = root / "app.sqlite"
    with Client(
        tools / "graph-mcp", app, "--allow-spec-changes", "--policy", "tested", "--structured-only"
    ) as agent:
        call = agent.call
        schemas = {s["name"]: s["inputSchema"] for s in agent.rpc("tools/list", {})["tools"]}
        assert "recovery" in schemas["stdlib.compose"]["properties"]["request"]["properties"]
        req = request()
        plan = call("stdlib.compose", request=req)
        assert plan["status"] == "compatible", plan
        ref = plan["resolution"]
        manifest = ref["manifest"]
        assert manifest["format"] == "graphc.resolution/5"
        canonical = manifest["request"]
        assert canonical["steps"][-1] == {"args": [["step", 0]], "cleanup_for": 0, "error": 30}
        assert canonical["result_step"] == plan["result_step"] == 2
        assert [s["key"] for s in plan["steps"]] == [
            "sqlite.open",
            "sqlite.put",
            "sqlite.get",
            "sqlite.close",
        ]
        assert call("stdlib.compose", request=canonical)["resolution"] == ref
        assert all(o["code"] != "unused_external_result" for o in plan["obligations"])
        report = plan["semantic_obligations"]
        assert report["package_resources_checked"] and report["peak_live"] == 1
        assert report["max_calls"] == dict.fromkeys(kv.CAPS, 1)
        assert plan["plan_stats"]["external_calls"] == 0
        # The policy cannot grant authority or turn unchecked outcomes into evidence.
        for change in ("unhandled", "unclosed", "wrong_state", "wrong_policy", "unmapped"):
            bad = copy.deepcopy(req)
            if change == "unhandled":
                del bad["steps"][1]["error"]
            if change == "unclosed":
                del bad["steps"][0]["defer"]
            if change == "wrong_state":
                bad["recovery"]["operations"]["sqlite.close"]["use"]["from"] = "Busy"
            if change == "wrong_policy":
                del bad["recovery"]["operations"]["sqlite.put"]
            if change == "unmapped":
                del bad["steps"][2]["error"]
            blocked = call("stdlib.compose", request=bad)
            assert not blocked["changes"] and blocked["status"] == "unknown", (change, blocked)
            if change == "wrong_state":
                issue = blocked["obligations"][0]
                assert issue["code"] == "semantic_obligations"
                assert issue["detail"]["error"] == "protocol_state"
                assert issue["detail"]["outstanding"][0]["kind"] == "DB"
        for change in ("future", "conditional", "depth", "misplaced"):
            bad = copy.deepcopy(req)
            if change == "future":
                bad["steps"][0]["defer"]["args"] = [["step", 1]]
            if change == "conditional":
                bad["steps"][0]["defer"]["when"] = ["literal", "bool", False]
            if change == "depth":
                bad["depth"] = 3
            if change == "misplaced":
                bad["steps"][1]["cleanup_for"] = 0
            error = call("stdlib.compose", request=bad, error=True)
            assert error["error"] == "composition", error
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=plan["changes"])
        cases = []
        for put, get, close, expected in (
            (True, True, True, {"ok": 42}),
            (False, None, True, {"error": 10}),
            (False, None, False, {"error": 10}),
            (True, False, True, {"error": 20}),
            (True, False, False, {"error": 20}),
            (True, True, False, {"error": 30}),
        ):
            replay = kv.transcript(42)
            rows = replay["calls"]
            rows[1]["result"] = put
            rows[3]["result"] = close
            if not put:
                rows.pop(2)
            elif not get:
                rows[2]["result"] = {"error": "missing"}
            cases.append((replay, expected))
            call(
                "add_test",
                tx=tx,
                subject=plan["entry"],
                args=[42],
                expected=expected,
                replay=replay,
            )
        call("commit", tx=tx)
        pinned = call("stdlib.compose", request={"resolution": ref})
        assert pinned["replayed"] and pinned["semantic_obligations"] == report
        assert pinned["stats"]["test_executions"] == 0
        for replay, expected in cases:
            checked = call("execute", id=plan["entry"], args=[42], replay=replay)
            assert checked["result"] == expected
            assert checked["stats"]["external_replayed"] == len(replay["calls"])
    entry = plan["entry"]
    base = json.loads((root / "links.json").read_text())
    links = base | {
        "format": "graphc.obligation-links/1",
        "entry": entry,
        "policy": report["policy"],
        "obligations": policy(),
    }
    options = [cli, "build", app, "--policy", "tested", "--root", entry, "--native"]
    denied = root / "denied"
    run(root, *options, root / "links.json", "--exe", denied, error="obligation_policy")
    assert not denied.exists()
    approved = save(root / "checked.json", links)
    results = []
    for flags in ([], ["--no-cache"]):
        binary = root / ("fresh" if flags else "warm")
        result = run(root, *options, approved, "--exe", binary, *flags)
        assert result["stats"]["external_calls"] == 0
        assert bool(result["stats"]["test_executions"]) == bool(flags)
        results.append((result["native"], result["artifact"]))
        assert program(binary, *kv.GRANTS, "817") == {"ok": 817}
    assert results[0] == results[1]

    project = root / "project"
    project.mkdir()
    run(project, cli, "init", "--template", "command", "--checked")
    run(project, cli, "add", "example.sqlite", "--packages", root / "sources.json")
    descriptor = {
        "format": "graphc.app/2",
        "entry": entry,
        "kind": "command",
        "obligations": policy(),
    }
    save(project / "graphc.app.json", descriptor)
    save(project / "graph.json", {"changes": plan["changes"]})
    tests = [
        {
            "op": "graph.add_test",
            "args": {"subject": entry, "args": [42], "expected": expected, "replay": replay},
        }
        for replay, expected in cases
    ]
    save(project / "tests.json", {"changes": tests})
    # Inspection and publication check exactly the launch policy in the
    # manifest. The additional application test requirement stays in force.
    for flags in ([], ["--no-cache"]):
        args = ["--locked", "--policy", "tested", *flags]
        inspected = run(project, cli, "obligations", *args)
        assert inspected["semantic_obligations"]["policy"] == report["policy"]
        assert inspected["resolutions"][0]["semantic_obligations"] == report
        tested = run(project, cli, "test", *args)
        assert tested["ok"]
        assert tested["semantic_obligations"] == inspected["semantic_obligations"]
        stats = tested["stats"]
        if flags:
            assert stats["obligation_walks"] and not stats.get("obligation_summary_reused")
        else:
            assert stats["obligation_summary_reused"] > 1, stats
            assert not stats["obligation_summary_executions"], stats
        wrong = subprocess.run(
            [cli, "obligations", "--locked", *flags],
            cwd=project,
            capture_output=True,
            timeout=30,
            check=False,
        )
        assert wrong.returncode == 2, wrong
        assert json.loads(wrong.stdout)["diagnostics"][0]["error"] == "stale_resolution"
    descriptor["obligations"]["operations"]["sqlite.put"]["effect"] = "lifecycle"
    save(project / "graphc.app.json", descriptor)
    run(project, cli, "test", "--locked", "--policy", "tested", error="obligation_policy")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run_checks(Path(work) / "checked", args.bin.resolve(), args.cc)
