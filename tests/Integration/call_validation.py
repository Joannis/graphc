"""Check the real inline adapter ABI without issuing provider grants."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import a, b, create
from service import Client, run
from specializations import stage


def samples():
    write, log = "store.commit", "log.entry"
    caps = {write: {"params": ["i64"], "result": "bool"},
            log: {"params": ["i64"], "result": "i64"}}

    def call(name, *args):
        return ["external", name, *args]

    value = {"record": {"ok": "bool", "x": "i64"}}
    compound = {"store.row": {"params": [value, "i64"], "result": value}}
    simple = {log: caps[log]}
    invoke = call(log, a)
    body = ["if", call(write, a), ["let", invoke, 303], 503]
    def commit():
        return call(write, a)

    def ignored(first, second):
        return ["let", first, ["let", second, 42]]

    return [
        create("accept", ["i64"], "bool", call(write, a), effects=[], capabilities={write: caps[write]}),
        create("echo", ["i64"], "i64", invoke, effects=[], capabilities=simple),
        create("different", ["i64"], "i64", call(log, 0), effects=[], capabilities=simple),
        create("repeat", ["i64"], "i64", ["let", invoke, invoke], effects=[], capabilities=simple),
        create("pair", ["i64"], "i64", ["sub", invoke, invoke], effects=[], capabilities=simple),
        create("both", ["i64"], "i64", call(log, invoke), effects=[], capabilities=simple),
        create("finish", ["i64"], "i64", body, effects=[], capabilities=caps),
        create("outer", ["i64"], "i64", ["call", "$finish", ["add", a, 1]], effects=[], capabilities=caps),
        create("branch", ["i64"], "i64", ["if", ["gt", a, 0], ["let", invoke, a], a], effects=[], capabilities=simple),
        create("io", [], "i64", ["emit", call(log, ["byte", 0])], effects=["input", "output"], capabilities=simple),
        create("multi", [value,"i64"], value, call("store.row", a, b), effects=[], capabilities=compound),
        create("left", ["i64"], "i64", ignored(commit(), invoke), effects=[], capabilities=caps),
        create("right", ["i64"], "i64", ignored(invoke, commit()), effects=[], capabilities=caps),
        create("log", ["i64"], "i64", ["let", invoke, 42], effects=[], capabilities=simple),
        create("twice", ["i64"], "i64", ignored(invoke, invoke), effects=[], capabilities=simple),
        create("other", ["i64"], "i64", ["let", call(log, ["add", a, 1]), 42],
               effects=[], capabilities=simple),
        create("returns", ["i64"], "i64", ["let", invoke, 0], effects=[], capabilities=simple),
        create("guard", ["i64"], "i64", ["let", invoke, ["div", 100, a]], effects=[], capabilities=simple),
        create("early", ["i64"], "i64", ["let", ["div", 100, a], ["let", invoke, ["div", 100, a]]],
               effects=[], capabilities=simple),
        create("loop", ["i64"], "i64", ["fold", 3, a, 0, call(log, ["local", 1])],
               effects=[], capabilities=simple),
        create("reply", [], "bool", call("system.ready"), effects=[],
               capabilities={"system.ready": {"params": [], "result": "bool"}}),
    ]


def main(tools, root):
    db = root / "external.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    targets = run(root, tools / "graphc", "version")["targets"]
    with Client(mcp, db, *flags) as agent:
        ids = stage(agent.call, samples())
    for optimization in [[], ["-O2"]]:
        with Client(mcp, db, *flags, *optimization) as agent:
            for triple in targets:
                def check(key, part="backend", candidate=None, **extra):
                    request = {"stage": part, **extra}
                    if candidate:
                        request["candidate"] = ids[candidate]
                    return agent.call("validate_translation", id=ids[key], triple=triple,
                                      request=request)

                for key in ids:
                    q = check(key)
                    assert q["status"] == "proven", (key, q)
                    assert q["machine_code_checked"] and not q["stats"]["jit_links"]
                    assert q["external_sites"] and q["provider_checked"] is False
                for part in ["llvm_ir", "object"]:
                    for src, dst, index in [("left", "right", 0), ("log", "other", 0),
                                            ("twice", "log", 1), ("log", "twice", 1),
                                            ("guard", "early", 0)]:
                        q = check(src, part, dst)
                        assert q["status"] == "disproven" and q["reason"] == "external_call", q
                        c = q["counterexample"]
                        assert c["call_index"] == index and c["canonical"]
                        assert c["replay"]["format"] == "graphc.replay/1"
                        if (src, dst) == ("left", "right"):
                            assert c["lowered_call"]["name"] == "log.entry"
                            assert c["replay"]["calls"][0]["name"] == "store.commit"
                        if dst == "other":
                            assert c["lowered_call"]["words"] == [1]
                        if src in ["twice", "guard"]:
                            assert c["lowered_call"] is None
                    assert check("guard", part, "early", requires=["ne", a, 0])["status"] == "proven"
                    assert check("echo", part, "different", requires=["eq", a, 0])["status"] == "proven"
                    mismatch = check("echo", part, "returns")
                    assert mismatch["status"] == "disproven" and mismatch["reason"] == "result"
                    ce = mismatch["counterexample"]
                    assert ce["source"]["result"] == ce["replay"]["calls"][0]["result"] == 1
                    assert ce["lowered"]["result"] == 0

    mode = {"stage": "backend"}
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        first = call("validate_translation", id=ids["outer"], request=mode)
        assert not first["stats"]["query_executions"]
        tx = call("begin")["tx"]
        call("mutate", id=ids["finish"], tx=tx, body=["if", ["external", "store.commit", a],
             ["let", ["external", "log.entry", ["add", a, 1]], 303], 503])
        updated = call("validate_translation", id=ids["outer"], request=mode, tx=tx)
        assert updated["status"] == "proven" and updated["artifact"] != first["artifact"]
        assert updated["stats"]["compilation_executions"] == 1
        call("commit", tx=tx)
        warm = call("validate_translation", id=ids["outer"], request=mode)
        assert not warm["stats"]["query_executions"] and not warm["stats"]["solver_checks"]
        assert warm["artifact"] == updated["artifact"]
    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=ids["outer"], request=mode)
        assert fresh["artifact"] == warm["artifact"]
        assert fresh["stats"]["solver_checks"] and not fresh["stats"]["query_reused"]

    rules = [{"op": "graph.validate_translation", "id": ids[name], "request": mode}
             for name in ("left", "right", "echo", "returns", "outer")]
    policy = root / "policy.json"
    policy.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": rules}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        q = call("verify", verbose=True)
        assert len(q["results"]) == len(rules)
        assert all(r["machine_code_checked"] for r in q["results"])
        # A proof authorizes no provider. Exercise the recorded negative
        # witnesses in the ordinary isolated execution worker.
        for src, dst in [("echo", "returns"), ("left", "right")]:
            req = {**mode, "candidate": ids[dst]}
            c = call("validate_translation", id=ids[src], request=req)["counterexample"]
            request = dict(args=c["args"], replay=c["replay"])
            result = call("execute", id=ids[src], **request)
            assert result["result"] == (1 if src == "echo" else 42)
            if dst == "returns":
                assert call("execute", id=ids[dst], **request)["result"] == 0
            else:
                assert "error" in call("execute", id=ids[dst], **request, error=True)
        assert call("execute", id=ids["echo"], args=[1], error=True)["error"] == "capability_denied"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
