"""Recover an isolated event host across restarts, races, failures and explicit upgrades."""

import argparse
import concurrent.futures
import json
import sqlite3
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from flow import create, trace
from live import edit, pins, result, step
from service import Client
from specializations import a, b, stage


def reducers(call):
    state = {"record": {"x": "i64", "n": "i64"}}
    val = ["add", ["field", b, "x"], a]
    after = ["record", {"x": val, "n": ["add", ["field", b, "n"], 1]}]
    return stage(call, [
        create("sum", ["i64", "i64"], result(), step(["add", a, b]), effects=[]),
        create("check", ["i64"], "bool", ["ge", a, 0], effects=[]),
        create("upgrade", ["i64"], state, ["record", {"x": a, "n": 0}], effects=[]),
        create("fail", ["i64"], state, ["record", {"x": ["div", a, 0], "n": 0}], effects=[]),
        create("second", ["i64", state], result(state), step(after, val), effects=[]),
        create("check2", [state], "bool", ["ge", ["field", a, "x"], 0], effects=[]),
        create("emit", ["i64", "i64"], result(), trace("ok", step(["add", a, b], ["byte", 0])),
               effects=["input", "output"]),
    ])


def history(call, name):
    start, items = {}, []
    while True:
        page = call("live_history", checkpoint=name, limit=2, **start)
        assert page["format"] == "graphc.live-checkpoint/1"
        items.extend(page["items"])
        if "next" not in page:
            break
        start = {"from": page["next"]}
    for newer, older in zip(items, items[1:]):
        assert newer["previous"] == older["head"]
        assert newer["serial"] == older["serial"] + 1
    assert all("state" not in item and "action" not in item for item in items)
    return items


def migrate(mcp, db, journal, ids):
    key = "score"
    with Client(mcp, db, "--live-store", journal) as agent:
        call = agent.call
        assert call("live_history", checkpoint=key)["items"] == []
        assert call("live_resume", checkpoint=key, error=True)["error"] == "checkpoint"
        assert call("live_history", checkpoint="../db", error=True)["error"] == "journal_key"
        active = call("live_start", checkpoint=key, id=ids["sum"], state=1, state_check=ids["check"])
        assert call("live_start", checkpoint=key, id=ids["sum"], state=99, error=True)["error"] == "conflict"
        assert call("live_step", **pins(active), event=10, error=True)["error"] == "field"
        assert call("live_step", **pins(active), event=10, request_id="", error=True)["error"] == "journal_key"
        failed = call("live_step", **pins(active), event=-3, request_id="x", error=True)
        assert failed["error"] == "state_invariant"
        first = call("live_step", **pins(active), event=2, request_id="x")
        assert first["state"] == 3 and not first["replayed"]
        assert first["stats"]["jit_links"] == 2
        retry = call("live_step", **pins(active), event=2, request_id="x")
        assert retry["receipt"] == first["receipt"] and retry["replayed"] and "stats" not in retry
        assert call("live_step", **pins(first), event=9, request_id="x", error=True)["error"] == "conflict"
        assert call("live_step", **pins(active), event=2, request_id="y", error=True)["error"] == "conflict"
        assert call("live_resume", checkpoint=key, if_head=active["head"], error=True)["error"] == "conflict"
        assert not call("live_receipt", instance=first["instance"], request_id="y")["found"]

        aim = dict(pins(first), id=ids["second"], state_check=ids["check2"])
        call("reload", **aim, migration=ids["fail"], error=True)
        preview = call("reload", **aim, migration=ids["upgrade"], preview=True)
        assert history(call, key)[0]["head"] == first["head"]
        applied = call("reload", **aim, migration=ids["upgrade"], if_review=preview["review"])
        assert applied["state"] == {"x": 3, "n": 0}
        assert applied["generation"] == 2 and applied["sequence"] == 1
        assert call("live_stop", **pins(applied))["closed"]

    for flags in ([], ["--no-cache"]):
        with Client(mcp, db, "--live-store", journal, *flags) as agent:
            call = agent.call
            active = call("live_resume", checkpoint=key, if_head=applied["head"])
            assert active["state"] == applied["state"] and active["code"] == applied["code"]
            # The post-state check executes every time. The migration never replays.
            assert active["stats"]["jit_links"] == 1
            if flags:
                assert active["stats"]["query_reused"] == 0
            else:
                assert active["stats"]["compilation_executions"] == 0
            reply = call("live_step", **pins(active), event=2, request_id="x")
            assert reply["state"] == active["state"] and reply["receipt"]["generation"] == 1
            assert reply["receipt_head"] == first["head"]
            assert reply["generation"] == 2 and reply["action"] == 3
            if flags:
                last = call("live_step", **pins(active), event=5, request_id="y")
                assert last["state"] == {"x": 8, "n": 1}
                rows = history(call, key)
                assert [row["operation"] for row in rows] == ["step", "reload", "step", "start"]
                assert rows[0]["head"] == last["head"]
    with Client(mcp, db, "--live-store", journal, "--policy", "tested") as strict:
        denied = strict.call("live_resume", checkpoint=key, rebind=True, if_head=last["head"], error=True)
        assert denied["status"] == "rejected" and not denied["ok"]
    with Client(mcp, db, "--live-store", journal, "-O2") as optimized:
        call = optimized.call
        assert call("live_resume", checkpoint=key, error=True)["error"] == "checkpoint"
        assert call("live_resume", checkpoint=key, rebind=True, error=True)["error"] == "field"
        rebound = call("live_resume", checkpoint=key, rebind=True, if_head=last["head"])
        assert rebound["generation"] == 3 and rebound["state"] == last["state"]
        assert rebound["status"] == "rebound" and rebound["code"] != last["code"]
        assert call("live_resume", checkpoint=key)["head"] == rebound["head"]
        assert history(call, key)[0]["operation"] == "rebind"


def captured(mcp, db, journal, ids):
    with Client(mcp, db, "--live-store", journal) as client:
        call = client.call
        initial = call("live_start", id=ids["emit"], state=12)
        assert call("live_step", **pins(initial), event=1, input="q", request_id="x",
                    error=True)["error"] == "checkpoint"
        moved = call("live_step", **pins(initial), event=1, input="q")
        saved = call("live_checkpoint", **pins(moved), checkpoint="io")
        assert saved["sequence"] == 1
        assert call("live_checkpoint", **pins(saved), checkpoint="copy", error=True)["error"] == "checkpoint"
        last = call("live_step", **pins(saved), event=2, input="b", request_id="bytes")
        assert last["action"] == ord("b") and last["output"]["data"] == "ok"
    with Client(mcp, db, "--live-store", journal) as client:
        call = client.call
        active = call("live_resume", checkpoint="io")
        reply = call("live_step", **pins(active), event=2, input={"hex": "62"}, request_id="bytes")
        assert reply["receipt"] == last["receipt"] and reply["replayed"]
        assert call("output", digest=reply["output"]["digest"])["data"] == "ok"
        bad = call("live_step", **pins(active), event=2, input="x", request_id="bytes", error=True)
        assert bad["error"] == "conflict"
        assert call("live_receipt", instance=active["instance"], request_id="bytes")["action"] == ord("b")
    with sqlite3.connect(journal) as con:
        con.execute("UPDATE journal SET attachment=x'6e6f' WHERE stream='io' AND request='bytes'")
    with Client(mcp, db, "--live-store", journal) as client:
        assert client.call("live_resume", checkpoint="io", error=True)["error"] == "journal_integrity"


def competing(mcp, db, journal, ids):
    with Client(mcp, db, "--live-store", journal) as a1, Client(mcp, db, "--live-store", journal) as a2:
        first = a1.call("live_start", id=ids["sum"], state=0, checkpoint="race")
        second = a2.call("live_resume", checkpoint="race")
        barrier = threading.Barrier(2)

        def compete(client, active, change):
            arguments = dict(pins(active), event=change, request_id="attempt-" + str(change))
            barrier.wait(timeout=10)
            answer = client.rpc("tools/call", {"name": "graph.live_step", "arguments": arguments})
            return answer["structuredContent"]

        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            candidates = [pool.submit(compete, a1, first, 3), pool.submit(compete, a2, second, 7)]
            replies = [future.result(timeout=12) for future in candidates]
        winner, = [index for index, result in enumerate(replies) if "error" not in result]
        assert replies[1-winner]["error"] == "conflict"
        old, instance = [(a1, first), (a2, second)][1-winner]
        assert old.call("live_status", instance=instance["instance"])["stale"]
        assert old.call("reload", **pins(instance), error=True)["error"] == "conflict"
        assert old.call("live_stop", **pins(instance))["closed"]
        recovered = old.call("live_resume", checkpoint="race")
        assert recovered["state"] == replies[winner]["action"] and recovered["sequence"] == 1
        assert len(history(old.call, "race")) == 2

        # A storage fault occurs after the worker finishes, before publication.
        with sqlite3.connect(journal) as con:
            con.execute("""CREATE TRIGGER reject_update BEFORE UPDATE ON heads
                           BEGIN SELECT raise(ABORT, 'no space'); END""")
        try:
            failed = old.call("live_step", **pins(recovered), event=1, request_id="retry", error=True)
            assert failed["error"] == "database"
            assert old.call("live_status", instance=recovered["instance"])["head"] == recovered["head"]
            assert len(history(old.call, "race")) == 2
            assert not old.call("live_receipt", instance=recovered["instance"], request_id="retry")["found"]
        finally:
            with sqlite3.connect(journal) as con:
                con.execute("DROP TRIGGER reject_update")
        final = old.call("live_step", **pins(recovered), event=1, request_id="retry")
        assert final["state"] == recovered["state"] + 1 and final["sequence"] == 2


def interrupted(cli, db, journal, ids, editor):
    args = [cli, "live", db, "--live-store", journal, "--follow"]
    request = {"event": 5, "request_id": "once"}
    with subprocess.Popen([*args, "--root", ids["sum"], "--checkpoint", "stable", "--state", "4"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True) as host:
        try:
            prior = json.loads(host.stdout.readline())
            host.stdin.write(json.dumps(request) + "\n")
            host.stdin.flush()
            # Simulate a lost reply. Observe only the committed journal through
            # an independent connection, then kill the host without reading stdout.
            end = time.monotonic() + 10
            with sqlite3.connect(journal) as con:
                while not con.execute("SELECT 1 FROM journal WHERE stream='stable' AND request='once'").fetchone():
                    assert time.monotonic() < end and host.poll() is None
                    time.sleep(0.01)
        finally:
            host.kill()
            host.wait(timeout=5)

    edit(editor.call, ids["sum"], step(["add", b, ["mul", a, 2]]))
    frames = [request, {"receipt": "once"}, {"event": 2, "request_id": "twice"},
              {"status": True}, request, {"event": 1}]
    done = subprocess.run([*args, "--resume", "stable"], input="".join(json.dumps(f) + "\n" for f in frames),
                          capture_output=True, timeout=30, text=True, check=True)
    resumed, retry, receipt, next_step, status, again, missing = map(json.loads, done.stdout.splitlines())
    assert resumed["state"] == 9 and resumed["commit"] == prior["commit"]
    assert retry["replayed"] and retry["action"] == 9 and "reloaded_from" not in retry
    assert receipt["receipt"] == retry["receipt"]
    assert next_step["state"] == 13 and next_step["generation"] == 2
    assert next_step["reloaded_from"] == prior["code"] and next_step["sequence"] == 2
    assert status["head"] == next_step["head"] and again["action"] == 9 and again["state"] == 13
    assert missing["error"] == "checkpoint" and missing["active"]["state"] == 13

    # A subsequent process crash with an uncommitted write cannot change
    # either part of the last acknowledged pair.
    with sqlite3.connect(journal) as writer:
        with subprocess.Popen([*args, "--resume", "stable"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as host:
            try:
                assert json.loads(host.stdout.readline())["head"] == status["head"]
                writer.execute("BEGIN IMMEDIATE")
                host.stdin.write('{"event":12,"request_id":"pending"}\n')
                host.stdin.flush()
                time.sleep(0.12)
                assert host.poll() is None
            finally:
                host.kill()
                host.wait(timeout=5)
                writer.rollback()
    recovered = subprocess.run([*args, "--resume", "stable"], input='{"receipt":"pending"}\n',
                               text=True, capture_output=True, timeout=12, check=True)
    head, absent = map(json.loads, recovered.stdout.splitlines())
    assert head["head"] == status["head"] and not absent["found"]


def main(tools, root):
    db, journal = root / "graph.db", root / "live.db"
    mcp = tools / "graph-mcp"
    with Client(mcp, db, "--allow-spec-changes") as editor:
        ids = reducers(editor.call)
        assert editor.call("live_start", id=ids["sum"], state=1, checkpoint="x",
                           error=True)["error"] == "checkpoint"
        assert not journal.exists()
        with Client(mcp, db, "--live-store", db) as bad:
            assert bad.call("live_history", checkpoint="x", error=True)["error"] == "schema"
        assert editor.call("verify")["ok"]
        migrate(mcp, db, journal, ids)
        captured(mcp, db, journal, ids)
        competing(mcp, db, journal, ids)
        interrupted(tools / "graphc", db, journal, ids, editor)
    # Copying the journal name into a different graph cannot substitute a
    # different commit with the same local integer.
    with Client(mcp, root / "other.db", "--live-store", journal, "--allow-spec-changes") as other:
        reducers(other.call)
        assert other.call("live_resume", checkpoint="race", error=True)["error"] == "checkpoint"
    with sqlite3.connect(db) as graph:
        assert not graph.execute("SELECT 1 FROM sqlite_schema WHERE name='journal'").fetchone()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
