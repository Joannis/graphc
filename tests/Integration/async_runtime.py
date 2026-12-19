"""Run typed actors through isolated workers, including cancellation and pressure."""
import argparse
import json
import signal
import subprocess
import tempfile
from copy import deepcopy
from pathlib import Path

from semantic_library import Client, FLAGS, create, uid

STATE = ["arg", 1]
EV = ["arg", 0]
KIND = ["field", EV, "kind"]
PEER = ["field", EV, "peer"]
MESSAGE = ["field", EV, "value"]


def stage(call):
    help = call("describe", topic="async")
    tx = call("begin")["tx"]
    example = call("batch", tx=tx, changes=help["changes"])["refs"]
    changes = []

    def if_event(name, yes, no):
        return ["if", ["eq", KIND, ["literal", help["event_kinds"], name]], yes, no]

    def action(kind, peer=0, value=STATE, timeout=0):
        return ["record", dict(kind=["literal", help["action_kinds"], kind],
                               peer=peer, value=value, timeout_ms=timeout)]

    def handler(name, choice, state=STATE):
        body = ["record", dict(action=choice, state=state)]
        changes.append(create(name, "function", dict(help["handler"], body=body)))

    def plan(name, *handlers, **settings):
        limits = dict(steps=64, deadline_ms=5000, workers=2, tasks=8, mailbox=2)
        limits.update(settings)
        changes.append(create(name, "environment",
                              dict(format=help["format"], handlers=list(map(uid, handlers)), **limits)))

    handler("echo", if_event("start", action("receive"), if_event("message",
            action("emit", value=["mul", MESSAGE, 2]), action("done", value=["add", STATE, 1]))),
            if_event("message", MESSAGE, STATE))
    plan("inbox", "echo", mailbox=1)
    # No output consumer can force the queue to exceed one item.
    handler("writer", ["if", ["lt", STATE, 4], action("emit"), action("done")], ["add", STATE, 1])
    plan("stream", "writer", mailbox=1)
    handler("sleepy", if_event("start", action("sleep", timeout=2500), action("done")))
    plan("sleep", "sleepy", mailbox=1)
    plan("deadline", "sleepy", deadline_ms=75)
    handler("timer", if_event("start", action("sleep", timeout=1),
            if_event("timer", action("receive", timeout=20),
                     if_event("timeout", action("done", value=9), action("done", value=0)))))
    plan("delay", "timer")
    handler("yield", action("yield"))
    plan("steps", "yield", steps=3)
    handler("bad_peer", action("spawn", 10))
    plan("invalid", "bad_peer")
    handler("guard", action("done", value=["assert", ["lt", STATE, 0], STATE]))
    handler("parent", if_event("start", action("spawn", 1),
            if_event("spawned", action("join", PEER), action("done", value=MESSAGE))))
    plan("failure", "parent", "guard")
    # Child sends to parent, then must be cancelled before the root can return.
    handler("sender", if_event("start", action("send", PEER, ["mul", STATE, 2]),
                               action("sleep", timeout=5000)))
    handler("canceller", if_event("start", action("spawn", 1),
            if_event("spawned", action("receive", PEER),
            if_event("message", action("cancel", PEER),
            if_event("cancelled", action("done"), action("done", value=-1))))),
            if_event("message", MESSAGE, STATE))
    plan("cancel", "canceller", "sender")
    handler("leaf", action("done", value=["add", STATE, 1]))
    # A full task table and a second attempt to consume a join both produce
    # normal events. Task 2 never becomes a new child with the same ticket.
    handler("once", if_event("start", action("spawn", 1),
            if_event("spawned", action("spawn", 1),
            if_event("full", action("join", 0, timeout=2000),
            if_event("joined", action("join", PEER),
            if_event("closed", action("done"), action("done", value=-1)))))),
            if_event("joined", MESSAGE, STATE))
    plan("bounded", "once", "leaf", tasks=2)
    # Slow/fast children are independent. Wait for either without relying
    # on arrival order, then drain the other result exactly once.
    handler("race", ["if", ["lt", STATE, 2], action("spawn", 1), ["if", ["lt", STATE, 4],
            action("join", 0), action("done", value=MESSAGE)]], ["add", STATE, 1])
    plan("select", "race", "leaf", workers=3)
    call("batch", tx=tx, changes=changes)
    assert call("commit", tx=tx)["ok"]
    return example, help


def pins(run):
    return dict(instance=run["instance"], sequence=run["sequence"])


def close(call, run):
    return call("async_close", **pins(run))


def finish(call, run):
    events = []
    for _ in range(32):
        run = call("async_poll", **pins(run), wait_ms=2500, limit=1)
        events.extend(x["value"] for x in run["events"])
        if run["terminal"] and not run["available"]:
            assert not run["workers_active"] and run["peak_workers"] <= 3
            assert close(call, run)["status"] == run["status"]
            return run, events
    raise AssertionError(run)


def launch(call, name, state=0):
    return call("async_start", id=uid(name), state=state)


def exercise(call):
    for name, state, expect in [("bounded", 9, 10), ("delay", 4, 9), ("cancel", 21, 42)]:
        result, events = finish(call, launch(call, name, state))
        assert not events and result["status"] == "done" and result["result"] == expect, result
        if name == "cancel":
            assert result["sent"] == 1 and result["cancelled"] == 1
        if name == "bounded":
            assert result["full"] == 1 and result["completed"] == 2
        if name == "delay":
            assert result["timeouts"] == 1
    race, _ = finish(call, launch(call, "select"))
    assert race["completed"] == 3 and race["result"] in (1, 2), race
    stream, events = finish(call, launch(call, "stream"))
    assert events == [0, 1, 2, 3] and stream["result"] == 4 and stream["emitted"] == 4
    old = launch(call, "inbox")
    sent = call("async_send", **pins(old), event=21)
    assert sent["accepted"] and sent["sequence"] == 1
    assert call("async_send", **pins(old), event=42, error=True)["error"] == "conflict"
    assert call("async_close", **pins(old), error=True)["error"] == "conflict"
    assert call("async_status", instance=sent["instance"])["sequence"] == 1
    result, events = finish(call, sent)
    assert result["result"] == 22 and events == [42]
    assert call("async_status", instance=sent["instance"], error=True)["error"] == "instance"
    sleeping = launch(call, "sleep")
    first = call("async_send", **pins(sleeping), event=7)
    blocked = call("async_send", **pins(first), event=9)
    assert first["accepted"] and not blocked["accepted"] and pins(first) == pins(blocked)
    stop = close(call, first)
    assert stop["status"] == "cancelled" and not stop["workers_active"]
    timed, _ = finish(call, launch(call, "deadline"))
    assert timed["status"] == "timeout" and "result" not in timed
    for name, code in (("failure", "assertion"), ("steps", "async_limit"), ("invalid", "async_action")):
        failed, _ = finish(call, launch(call, name))
        assert failed["status"] == "failed" and failed["diagnostic"]["code"] == code, failed
        assert "result" not in failed
        if name == "failure":
            assert failed["diagnostic"]["task"] == 2 and failed["diagnostic"]["node"] == uid("guard")
    runs = [launch(call, "sleep") for _ in range(4)]
    assert call("async_start", id=uid("sleep"), state=0, error=True)["error"] == "limit"
    for r in runs:
        assert close(call, r)["terminal"]


def invalid(call, help):
    tx = call("begin")["tx"]
    decl = dict(help["changes"][2]["args"]["payload"], handlers=[uid("echo")])
    for key, value in [("tasks", 0), ("workers", 9), ("mailbox", 33), ("steps", 4097),
                       ("deadline_ms", 60001), ("handlers", [uid("echo"), uid("echo")])]:
        payload = dict(decl)
        payload[key] = value
        assert call("create", tx=tx, kind="environment", payload=payload, error=True)["error"] == "async"
    call("abort", tx=tx)
    for change in ("type", "effect"):
        tx = call("begin")["tx"]
        bad = deepcopy(help["changes"])
        payload = bad[0]["args"]["payload"]
        if change == "type":
            payload["interface"]["params"][0]["record"]["peer"] = "bool"
        else:
            payload["effects"] = ["output"]
        assert call("batch", tx=tx, changes=bad, error=True)["error"] == "async"
        call("abort", tx=tx)
    assert call("async_start", id=uid("echo"), state=0, error=True)["error"] == "async"
    assert call("async_start", id=uid("inbox"), state=True, error=True)["error"] in ("type", "value")


def cli(tools, db, tree):
    base = [tools / "graphc", "async", db, "--root"]
    result = subprocess.run([*base, tree, "--state", "41"], check=True, capture_output=True, timeout=15)
    assert json.loads(result.stdout)["result"] == 42
    reply = subprocess.run([*base, uid("inbox"), "--interactive"], text=True, capture_output=True,
                           input='0\n{"send":4}\n{"poll":3000}\n{"poll":3000}\n', timeout=15)
    rows = list(map(json.loads, reply.stdout.splitlines()))
    assert not reply.returncode and rows[-1]["result"] == 5, (reply, rows)
    assert any(event["value"] == 8 for row in rows for event in row.get("events", []))
    deadline = subprocess.run([*base, uid("deadline"), "--state", "1"], capture_output=True, timeout=15)
    assert deadline.returncode == 124 and json.loads(deadline.stdout)["status"] == "timeout"
    with subprocess.Popen([*base, uid("sleep"), "--state", "1", "--verbose"],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
        assert json.loads(proc.stdout.readline())["sequence"] == 0
        proc.send_signal(signal.SIGTERM)
        out, err = proc.communicate(timeout=5)
        assert proc.returncode == 130 and json.loads(out)["status"] == "cancelled", (out, err)


def run(tools, db):
    with Client(tools / "graph-mcp", db, *FLAGS) as agent:
        call = agent.call
        example, help = stage(call)
        initial = call("async_start", id=example["tree"], state=41, verbose=True)
        assert finish(call, initial)[0]["result"] == 42
        warm = call("async_start", id=example["tree"], state=41, verbose=True)
        assert warm["code"] == initial["code"] and not warm["stats"]["compilation_executions"]
        assert finish(call, warm)[0]["result"] == 42
        exercise(call)
        invalid(call, help)
    with Client(tools / "graph-mcp", db, *FLAGS, "--no-cache") as cold:
        fresh = cold.call("async_start", id=example["tree"], state=41, verbose=True)
        assert fresh["stats"]["compilation_executions"]
        assert fresh["objects"] == initial["objects"] and fresh["code"] == initial["code"]
        assert finish(cold.call, fresh)[0]["result"] == 42
    cli(tools, db, example["tree"])
    with Client(tools / "graph-mcp", db, *FLAGS) as agent:
        call = agent.call
        active = launch(call, "inbox")
        tx = call("begin")["tx"]
        action = ["record", dict(kind=["literal", help["action_kinds"], "done"],
                                 peer=0, value=99, timeout_ms=0)]
        call("mutate", tx=tx, id=uid("echo"), body=["record", dict(state=STATE, action=action)])
        assert call("commit", tx=tx)["ok"]
        after = launch(call, "inbox")
        assert after["code"] != active["code"]
        assert finish(call, after)[0]["result"] == 99
        old = call("async_send", **pins(active), event=21)
        assert finish(call, old)[0]["result"] == 22
    with Client(tools / "graph-mcp", db, "--policy", "tested") as strict:
        denied = strict.call("async_start", id=example["tree"], state=1, error=True)
        assert denied["status"] == "rejected" and "instance" not in denied


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve(), Path(work) / "async.sqlite")
