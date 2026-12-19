"""Stateful event processing across verified generation changes in live clients."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from flow import create, trace
from service import Client
from specializations import a, b, stage


def pins(response):
    return {k: response[k] for k in ("instance", "generation", "sequence")}


def result(state="i64"):
    return {"record": {"state": state, "action": "i64"}}


def step(value, action=None):
    return ["record", {"state": value, "action": action if action is not None else value}]


def edit(call, node, body):
    return stage(call, [{"op": "graph.mutate", "args": {"id": node, "body": body}}])


def running(cli, db, call, entry):
    # This is one persistent application process. A separate MCP session
    # publishes a new generation to the same store between two events.
    with subprocess.Popen([cli, "live", db, "--root", entry, "--follow"], text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        def send(value):
            proc.stdin.write(json.dumps(value) + "\n")
            proc.stdin.flush()
            line = proc.stdout.readline()
            assert line, proc.stderr.read()
            return json.loads(line)

        try:
            active = send(40)
            assert active["state"] == 40
            assert send({"event": 2})["state"] == 42
            edit(call, entry, step(["add", b, ["mul", a, 2]]))
            changed = send({"event": -1})
            assert changed["state"] == 40 and changed["reloaded_from"] == active["code"]
            assert changed["generation"] == 2 and changed["sequence"] == 2
            assert send({"event": "oops"})["active"]["state"] == 40
            assert send({"status": True})["state"] == 40
            assert send({"event": 1})["action"] == 42
            edit(call, entry, step(["add", b, a]))
            assert send({"event": 2, "pinned": True})["state"] == 46
            verify = send({"reload": {"preview": True}})
            assert verify["status"] == "preview"
            assert send({"reload": {"if_review": verify["review"]}})["generation"] == 3
            assert send({"event": 2})["state"] == 48
        finally:
            proc.stdin.close()
            assert proc.wait(timeout=10) == 0, proc.stderr.read()


def main(tools, root):
    db, cli, mcp = root / "live.sqlite", tools / "graphc", tools / "graph-mcp"
    flags = ["--allow-spec-changes", "--timeout-ms", "12000"]
    state = {"record": {"x": "i64", "n": "i64"}}
    val = ["add", ["field", b, "x"], a]
    after = ["record", {"x": val, "n": ["add", ["field", b, "n"], 1]}]
    nonnegative = ["ge", a, 0]
    with Client(mcp, db, *flags) as client:
        call = client.call
        sample = call("describe", topic="live")
        records = [
            {"op": "graph.create", "args": {"kind": "function", "id": "$sum", "payload": sample["payload"]}},
            create("check", ["i64"], "bool", ["call", "$valid", a], effects=[]),
            create("valid", ["i64"], "bool", nonnegative, effects=[]),
            create("guard", ["i64", "i64"], result(), step(["div", b, a]), effects=[]),
            create("upgrade", ["i64"], state, ["record", {"x": a, "n": 0}], effects=[]),
            create("broken", ["i64"], state, ["record", {"x": ["div", a, 0], "n": 0}], effects=[]),
            create("v2", ["i64", state], result(state), step(after, val), effects=[]),
            create("v2check", [state], "bool", ["ge", ["field", a, "x"], 0], effects=[]),
            create("other", ["bool", "i64"], result(), step(b), effects=[]),
            create("emit", ["i64", "i64"], result(), trace("ok", step(["add", a, b], ["byte", 0])),
                   effects=["input", "output"]),
        ]
        for item in records:
            item["args"]["payload"].setdefault("effects", [])
        ids = stage(call, records)
        entry = ids["sum"]
        initial = call("live_start", id=entry, state=10, state_check=ids["check"])

        def current():
            return call("live_status", instance=initial["instance"])

        def reload(previous, **fields):
            return call("reload", **pins(previous), **fields)

        def event(previous, value, **fields):
            return call("live_step", **pins(previous), event=value, **fields)

        first = event(initial, 3)
        assert first["state"] == first["action"] == 13 and first["stats"]["jit_links"] == 2
        assert event(initial, 3, error=True)["error"] == "conflict"
        assert event(first, -14, error=True)["error"] == "state_invariant"
        assert current()["state"] == 13 and current()["sequence"] == 1
        edit(call, entry, step(["add", b, ["mul", a, 2]]))
        pinned = event(first, 1)
        assert pinned["state"] == 14 and pinned["commit"] == initial["commit"]
        candidate = reload(pinned, preview=True)
        assert candidate["active"]["code"] == first["code"] and current()["generation"] == 1
        assert reload(pinned, if_review="0"*64, error=True)["error"] == "conflict"
        assert reload(pinned, snapshot=initial["commit"], if_review=candidate["review"], error=True)["error"] == "conflict"
        active = reload(pinned, if_review=candidate["review"])
        assert active["generation"] == 2 and active["state"] == 14 and active["sequence"] == 2
        assert event(pinned, 7, error=True)["error"] == "conflict"
        live = event(active, 7)
        assert live["state"] == live["action"] == 28 and live["stats"]["compilation_executions"] == 0
        for bad in (dict(id=ids["other"]), dict(id=ids["v2"]), dict(id=ids["emit"]),
                    dict(id=ids["v2"], migration=ids["upgrade"]), dict(state_check=ids["valid"])):
            assert reload(live, error=True, **bad)["error"] == "incompatible_reload"
            assert pins(current()) == pins(live)
        to = dict(id=ids["v2"], state_check=ids["v2check"])
        assert reload(live, migration=ids["broken"], error=True, **to)["error"] == "division"
        assert current()["state"] == 28
        switched = reload(live, migration=ids["upgrade"], **to)
        assert switched["migrated"] and switched["state"] == {"x": 28, "n": 0}
        changed = event(switched, 7)
        assert changed["state"] == {"x": 35, "n": 1} and changed["action"] == 35
        assert call("live_stop", **pins(changed))["state"] == changed["state"]
        assert call("live_status", instance=initial["instance"], error=True)["error"] == "instance"

        guarded = call("live_start", id=ids["guard"], state=30)
        assert event(guarded, 0, error=True)["error"] == "division"
        assert event(guarded, 2)["state"] == 15
        io = call("live_start", id=ids["emit"], state=8, state_check=ids["check"])
        ok = event(io, 2, input="q")
        assert ok["output"]["data"] == "ok" and ok["action"] == 113
        assert event(ok, -25, input="z", error=True)["error"] == "state_invariant"
        assert call("live_status", instance=io["instance"])["state"] == 10
        assert call("output", digest=ok["output"]["digest"])["data"] == "ok"
        edit(call, ids["valid"], True)
        assert reload(ok, error=True)["error"] == "incompatible_reload"
        assert event(ok, -11, input="a", error=True)["error"] == "state_invariant"
        older = reload(ok, snapshot=ok["commit"])
        assert older["state"] == 10
        assert event(older, 1, input="b")["state"] == 11
        edit(call, entry, step(["add", b, a]))
        running(cli, db, call, entry)
        warm = call("live_start", id=entry, state=1)
        assert event(warm, 1)["state"] == 2
        with Client(mcp, db, "--no-cache", "--timeout-ms", "12000") as other:
            fresh = other.call("live_start", id=entry, state=1)
            assert fresh["code"] == warm["code"] and fresh["stats"]["query_reused"] == 0
            assert other.call("live_step", **pins(fresh), event=1)["state"] == 2
            other.call("live_status", instance=warm["instance"], error=True)

    # A weaker branch writer cannot bypass a running session's launch policy.
    strict = root / "tested.sqlite"
    with Client(mcp, strict, *flags) as editor:
        tx = editor.call("begin")["tx"]
        node = editor.call("create", tx=tx, kind="function", payload=sample["payload"])["id"]
        editor.call("add_test", tx=tx, subject=node, args=[3, 5], expected={"action": 8, "state": 8})
        assert editor.call("commit", tx=tx)["ok"]
        with Client(mcp, strict, "--policy", "tested") as app:
            live = app.call("live_start", id=node, state=4)
            assert live["ok"] and live["obligations"] == 1
            stage(editor.call, [create("unchecked", ["i64"], "i64", a, effects=[])])
            denied = app.call("reload", **pins(live), error=True)
            assert not denied["ok"] and denied["active"]["state"] == 4
            assert app.call("live_step", **pins(live), event=6)["state"] == 10


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
