"""Flow classifications across installed packages, callers, and checked applications."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import create
from native_bindings import Client, run, save
from specializations import a, stage


secret = {"labels": ["Private"]}


def boundary(params, result, **kw):
    return {"format": "graphc.classification/1", "params": params, "result": result, **kw}


def module(name, target, params, result, classification, effects=()):
    desc = {"target": "$" + target, "interface": {"params": params, "result": result},
            "effects": list(effects), "classification": classification}
    payload = {"format": "graphc.exports/2", "interface": {"exports": {name: desc}}}
    return {"op": "graph.create", "args": {"kind": "module", "id": "$" + name, "payload": payload}}


def inspect(tools, root):
    db = root / "flow.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="information_flow")
        use = ["call", "$source", a]
        other = ["call", "$helper", a]
        private = ["call", "$source", 1]
        ids = stage(call, [
            create("source", ["i64"], "i64", a, effects=[]),
            create("helper", ["i64"], "i64", a, effects=[]),
            create("entry", ["i64"], "i64", ["add", use, other], effects=[]),
            create("leak", ["i64"], "i64", ["if", ["gt", use, 0], ["emit", 1], 0], effects=["output"]),
            create("read", [], "i64", ["input_length"], effects=["input"]),
            create("alias", [], "i64", ["let", ["call", "$read"], ["input_length"]], effects=["input"]),
            create("sink", ["i64"], "i64", 0, effects=[]),
            create("transfer", [], "i64", ["call", "$sink", private], effects=[]),
            create("fold", [], "i64", ["fold", 3, 3, 0, ["add", ["local", 0], private]], effects=[]),
            create("later", [], "i64", ["fold", 3, 3, 0,
                   ["let", ["call", "$sink", ["local", 0]], private]], effects=[]),
            create("redact", [], "i64", ["external", "test.clean", private], effects=[],
                   capabilities={"test.clean": {"params": ["i64"], "result": "i64"}}),
            module("feed", "source", ["i64"], "i64", guide["classification"]),
            module("publicSink", "sink", ["i64"], "i64", boundary([{}], {})),
            module("stream", "read", [], "i64", boundary([], secret, input_labels=["Private"]), ["input"]),
        ])

        def check(name, **policy):
            return call("information_flow", id=ids[name], request=policy, verbose=True)

        leak = check("entry")
        assert leak["format"] == guide["format"] and leak["status"] == "incompatible"
        assert leak["diagnostic"]["error"] == "information_flow" and "Private" in leak["diagnostic"]["message"]
        success = check("entry", result=secret)
        assert success["status"] == "compatible", success
        assert success["information_flow"]["result_labels"] == ["Private"]
        assert set(success["information_flow"]["classifications"]) == {ids["source"]}
        assert check("entry", result=secret)["stats"]["query_executions"] == 0
        assert check("entry", result=secret, params=[{"labels": ["Other"]}])["status"] == "incompatible"
        assert check("leak", result=secret)["status"] == "incompatible"
        assert check("alias")["status"] == "incompatible"
        assert check("alias", result=secret)["information_flow"]["input_labels"] == ["Private"]
        assert "publicSink argument" in check("transfer")["diagnostic"]["message"]
        assert check("fold")["status"] == "incompatible"
        assert check("fold", result=secret)["status"] == "compatible"
        assert "publicSink argument" in check("later", result=secret)["diagnostic"]["message"]
        op = {"format": "graphc.operation/1", "effect": "read", "params": [secret]}
        assert check("redact", operations={"test.clean": op})["status"] == "incompatible"
        op["clears"] = ["Private"]
        clean = check("redact", operations={"test.clean": op})
        assert clean["information_flow"]["trusted_clears"] == {"test.clean": ["Private"]}
        rejected = call("information_flow", id=ids["entry"], request={"classifications": {}}, error=True)
        assert rejected["error"] == "obligation_policy"
        bad = call("information_flow", id=ids["entry"],
                   request={"format": "graphc.obligations/2", "classifications": {}}, error=True)
        assert bad["error"] == "obligation_policy"
        tx = call("begin")["tx"]
        payload = call("query", id=ids["feed"], fields=["payload"])["payload"]
        export = payload["interface"]["exports"]["feed"]
        export["classification"] = boundary([secret], {})
        call("mutate", id=ids["feed"], tx=tx, payload=payload)
        broken = call("information_flow", id=ids["entry"], tx=tx, request={"result": secret})
        assert broken["status"] == "incompatible" and "feed result" in broken["diagnostic"]["message"]
        export["classification"] = boundary([{}], {})
        call("mutate", id=ids["feed"], tx=tx, payload=payload)
        cleared = call("information_flow", id=ids["entry"], tx=tx, request={"result": secret}, verbose=True)
        assert cleared["status"] == "compatible" and cleared["policy"] != success["policy"]
        assert cleared["information_flow"]["result_labels"] == []
        assert cleared["stats"]["queries"]["obligation_summary"]["reused"] > 0
        export["classification"] = boundary([{}], {"labels": ["X", "X"]})
        assert call("mutate", id=ids["feed"], tx=tx, payload=payload, error=True)["error"] == "module"
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("information_flow", id=ids["entry"], request={"result": secret})
        assert fresh["policy"] == success["policy"] and fresh["information_flow"] == success["information_flow"]
        assert not fresh["stats"]["query_reused"]


def read(path):
    return json.loads(path.read_bytes())


def package(tools, root):
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    ws, app = root / "ws", root / "consumer"
    ws.mkdir()
    app.mkdir()
    for name in ("local.source", "local.wrap"):
        run(ws, cli, "package", "init", name)
    source, wrapper = ws / "local.source", ws / "local.wrap"
    exports = read(source / "exports.json")
    target = exports["exports"]["identity"]
    rule = boundary([secret], secret)
    exports["exports"]["identity"] = {"target": target, "classification": rule}
    exports["exports"]["identity"]["classification"] = boundary([secret], {})
    save(source / "exports.json", exports)
    run(ws, cli, "package", "build", error="information_flow")
    exports["exports"]["identity"]["classification"] = rule
    save(source / "exports.json", exports)
    manifest = read(wrapper / "package.json")
    manifest["dependencies"] = {"local.source": "*"}
    save(wrapper / "package.json", manifest)
    graph = read(wrapper / "graph.json")
    graph["changes"][0]["args"]["payload"]["body"] = ["call", target, a]
    save(wrapper / "graph.json", graph)
    laws = read(wrapper / "contracts.json")
    claim = read(source / "contracts.json")["changes"][0]["args"]["id"]
    laws["changes"][0]["args"]["payload"]["contract"]["assumptions"] = [claim]
    save(wrapper / "contracts.json", laws)
    build = run(ws, cli, "package", "build", "--verbose")
    pin = build["members"][0]["interface"]["exports"]["identity"]["classification"]
    assert pin == rule and "identity" in build["members"][0]["classification_checks"]
    catalog = build["sources"]
    run(ws, cli, "package", "build", "--locked")
    with Client(mcp, None, "--project", app, "--packages", catalog, "--allow-spec-changes") as client:
        call = client.call
        call("app_init", template="command", checked=True)
        run(app, cli, "add", "local.wrap", "--packages", catalog)
        descriptor = read(app / "graphc.app.json")
        descriptor["imports"] = {"id": ["local.wrap", "identity"]}
        graph = read(app / "graph.json")
        graph["changes"][0]["args"]["payload"]["body"] = ["block", ["return", ["call", "$id", 42]]]
        save(app / "graph.json", graph)
        save(app / "graphc.app.json", descriptor)
        rejected = call("app_obligations", locked=True, error=True)
        assert rejected["diagnostic"]["error"] == "information_flow", rejected
        assert rejected["classifications"][target]["source"] == "local.source.identity"
        assert call("app_test", locked=True, error=True)["error"] == "information_flow"
        assert call("app_build", locked=True, error=True)["error"] == "information_flow"
        old = {k: v for k, v in descriptor.items() if k != "obligations"}
        save(app / "graphc.app.json", {**old, "format": "graphc.app/1"})
        assert call("app_test", locked=True, error=True)["error"] == "obligation_policy"
        descriptor["obligations"]["result"] = secret
        save(app / "graphc.app.json", descriptor)
        report = call("app_obligations", locked=True)["semantic_obligations"]
        assert report["information_flow"]["classifications"][target]["classification"] == rule
        assert call("app_test", locked=True)["ok"]
        built = call("app_build", locked=True)
        assert built["semantic_obligations"]["policy"] == report["policy"]
        assert call("app_run", locked=True)["result"] == 42
        assert call("app_test", locked=True)["unchanged"]
    cold = run(app, cli, "obligations", "--no-cache", "--locked", "--packages", catalog)
    assert cold["semantic_obligations"] == report


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    tools = parser.parse_args().bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        inspect(tools, Path(work))
    with tempfile.TemporaryDirectory() as work:
        package(tools, Path(work))
