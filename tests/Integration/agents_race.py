"""Independent MCP processes race to publish on a shared SQLite branch head."""
import json
import sqlite3
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, closing
from pathlib import Path
from threading import Barrier

cli, server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import ARG, RESULT, Client, contract, function

agents = 4


def race(pool, task):
    start = Barrier(agents, timeout=30)

    def sync(index):
        start.wait()
        return task(index)

    return list(pool.map(sync, range(agents)))


with tempfile.TemporaryDirectory() as work, ThreadPoolExecutor(agents) as pool, ExitStack() as stack:
    db = Path(work) / "shared.sqlite"

    def open_store(_):
        response = subprocess.run([cli, "call", db, "graph.history"], capture_output=True,
                                  check=False, timeout=30)
        assert response.returncode == 0, response.stderr
        return json.loads(response.stdout)["items"]

    assert race(pool, open_store) == [[1]] * agents
    # Hold the last initialization writer's reservation while a second
    # connection tries to switch a rollback-journal store into WAL mode.
    with closing(sqlite3.connect(db)) as writer:
        assert writer.execute("PRAGMA journal_mode=DELETE").fetchone() == ("delete",)
        writer.execute("BEGIN IMMEDIATE")
        with subprocess.Popen([cli, "call", db, "graph.history"], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as opener:
            try:
                opener.wait(timeout=0.25)
            except subprocess.TimeoutExpired:
                pass
            finally:
                writer.rollback()
            out, err = opener.communicate(timeout=10)
            assert opener.returncode == 0 and json.loads(out)["items"] == [1], err
    with closing(sqlite3.connect(db)) as check:
        assert check.execute("PRAGMA journal_mode").fetchone() == ("wal",)
    clients = [stack.enter_context(Client(server, db, "--policy", "critical", "--jobs", "2"))
               for _ in range(agents)]
    seed = clients[0].call
    tx = seed("begin")["tx"]
    fn = seed("create", tx=tx, kind="function", payload=function(ARG))["id"]
    seed("create", tx=tx, kind="contract", payload=contract(fn, ["eq", RESULT, ARG]))
    seed("add_test", tx=tx, subject=fn, args=[42], expected=42)
    head = seed("commit", tx=tx)["committed"]
    initial = head
    before = seed("query", id=fn)
    published = [before["revision"]]
    for turn in range(3):
        drafts = [c.call("begin") for c in clients]
        assert all(draft["base"] == head for draft in drafts)
        # The first wave also races identical query inputs. Further waves
        # deliberately stage distinct implementations of the same guarantee.
        bodies = [["sub", ["add", ARG, n], n] for n in
                  ([1] * agents if turn == 0 else range(turn * agents, (turn + 1) * agents))]

        def stage(i, drafts=drafts, bodies=bodies, revision=before["revision"]):
            return clients[i].call("mutate", id=fn, tx=drafts[i]["tx"],
                                   if_revision=revision, body=bodies[i])

        staged = race(pool, stage)
        for i, client in enumerate(clients):
            assert client.call("query", id=fn) == before
            assert client.call("query", tx=drafts[i]["tx"], id=fn, fields=["body"])["body"] == bodies[i]

        def publish(i, drafts=drafts):
            return clients[i].rpc("tools/call", {
                "name": "graph.commit", "arguments": {"tx": drafts[i]["tx"]}})

        results = race(pool, publish)
        winners = [i for i, r in enumerate(results) if not r["isError"]]
        assert len(winners) == 1, results
        winner = winners[0]
        committed = results[winner]["structuredContent"]
        assert committed["ok"] and committed["committed"] > head
        head = committed["committed"]
        published.append(staged[winner]["revision"])
        before = seed("query", id=fn)
        assert before["revision"] == published[-1] and before["payload"]["body"] == bodies[winner]
        for i, client in enumerate(clients):
            assert client.call("query", id=fn) == before
            if i != winner:
                assert results[i]["structuredContent"]["error"] == "conflict", results[i]
                token = drafts[i]["tx"]
                local = client.call("query", id=fn, tx=token)
                assert local["revision"] == staged[i]["revision"]
                assert local["payload"]["body"] == bodies[i]
                client.call("abort", tx=token)
        assert seed("query", snapshot=initial, id=fn)["payload"]["body"] == ARG
        assert seed("verify")["stats"]["query_executions"] == 0

    history = seed("history", id=fn)
    assert [r["revision"] for r in history["items"]] == published[::-1]
    assert seed("history")["total"] == len(published) + 1
    assert seed("execute", id=fn, args=[42])["result"] == 42
    fresh = subprocess.run([cli, "verify", db, "--no-cache", "--policy", "critical"],
                           capture_output=True, check=True, timeout=30)
    assert json.loads(fresh.stdout)["stats"]["query_reused"] == 0
