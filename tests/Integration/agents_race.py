"""Independent MCP processes race to publish on a shared SQLite branch head."""
import json
import sqlite3
import subprocess
import sys
import tempfile
import time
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

# Scheduling is independent of branch-head CAS. Each cohort races one
# persistent function claim and takes a distinct function independently.
for concurrency in (1, 2, 4, 8):
    with tempfile.TemporaryDirectory() as work, ExitStack() as stack:
        db = Path(work) / "claims.sqlite"
        peers = [stack.enter_context(Client(server, db, "--no-mutation-testing"))
                 for _ in range(concurrency)]
        call = peers[0].call
        tx = call("begin")["tx"]
        subjects = [call("create", tx=tx, kind="function", payload=function(ARG))["id"]
                    for _ in range(concurrency + 1)]
        base = call("commit", tx=tx)["committed"]
        shared = subjects[0]
        older = call("begin")["tx"]
        call("mutate", tx=older, id=shared, body=["add", ARG, 1])
        start = Barrier(concurrency, timeout=30)

        def claim(i):
            args = dict(id=shared, owner=f"agent-{i}", if_base=base,
                        request_id=f"shared-{i}", ttl_ms=30_000)
            start.wait()
            result = peers[i].rpc("tools/call", {"name": "graph.claim", "arguments": args})
            return args, result

        with ThreadPoolExecutor(concurrency) as pool:
            started = time.perf_counter_ns()
            raced = list(pool.map(claim, range(concurrency)))
            contention_ms = (time.perf_counter_ns() - started) / 1e6
        print(json.dumps({"clients": concurrency, "samples": 1,
                          "contending_claim_wall_ms": contention_ms}))
        winners = [(args, result["structuredContent"]) for args, result in raced
                   if not result["isError"]]
        assert len(winners) == 1, raced
        args, granted = winners[0]
        assert granted == call("claim", **args) and granted["status"] == "active"
        assert call("claim", error=True, **dict(args, ttl_ms=2))["error"] == "claim_conflict"

        def disjoint(i):
            return peers[i].call("claim", id=subjects[i + 1], owner=f"agent-{i}",
                                 if_base=base, request_id=f"disjoint-{i}", ttl_ms=30_000)

        with ThreadPoolExecutor(concurrency) as pool:
            claimed = list(pool.map(disjoint, range(concurrency)))
        assert len({receipt["claim"] for receipt in claimed}) == concurrency
        for receipt in claimed:
            call("claim_release", **{key: receipt[key] for key in ("id", "owner", "claim")})
        owners = call("work", snapshot=base, ids=subjects)
        assert len(owners["groups"]) == len(subjects)
        entry = next(row for row in owners["items"] if row["id"] == shared)
        assert entry["owner"] == granted["owner"] and "claim" not in entry

        request = dict(id=shared, owner=granted["owner"], claim=granted["claim"])
        assert call("commit", tx=older, error=True)["error"] == "claim_conflict"
        assert call("history")["head"] == base
        assert call("query", tx=older, id=shared)["payload"]["body"] == ["add", ARG, 1]
        call("abort", tx=older)
        protected = call("begin")["tx"]
        write = dict(id=shared, body=["add", ARG, 1])
        refused = call("mutate", tx=protected, error=True, **write)
        assert refused["error"] == "claim_conflict", refused
        call("abort", tx=protected)
        fenced = call("begin", claims=[request])["tx"]
        call("mutate", tx=fenced, **write)
        refused = call("mutate", tx=fenced, id=subjects[1], body=0, error=True)
        assert refused["error"] == "claim_scope", refused
        renewal = dict(request, request_id="renew-shared", ttl_ms=30_000)
        renewed = call("claim_renew", **renewal)
        assert renewed == call("claim_renew", **renewal)
        assert call("claim_release", **request) == call("claim_release", **request)
        takeover = call("claim", id=shared, owner="replacement", if_base=base,
                        request_id="replace", ttl_ms=30_000)
        assert takeover["claim"] != request["claim"]
        assert call("claim", **args)["status"] == "superseded"
        assert call("commit", tx=fenced, error=True)["error"] == "claim_stale"
        assert call("query", id=shared)["payload"]["body"] == ARG
        call("abort", tx=fenced)

        # A dead client leaves a bounded reservation, not a held DB lock.
        orphan = Client(server, db, "--no-mutation-testing")
        orphaned = orphan.call("claim", id=subjects[1], owner="crashed", if_base=base,
                               request_id="orphan", ttl_ms=1000)
        orphan.process.kill()
        orphan.process.wait(timeout=10)
        orphan.process.stdin.close()
        orphan.process.stdout.close()
        delay = orphaned["expires_at_ms"] / 1000 - time.time()
        if delay > 0:
            time.sleep(delay + 0.02)
        orphan_request = {key: orphaned[key] for key in ("id", "owner", "claim")}
        assert call("claim_renew", request_id="late", ttl_ms=1000, error=True,
                    **orphan_request)["error"] == "claim_stale"
        replacement = call("claim", id=subjects[1], owner="replacement", if_base=base,
                           request_id="after-crash", ttl_ms=30_000)
        new_fence = {key: replacement[key] for key in ("id", "owner", "claim")}
        tx = call("begin", claims=[new_fence])["tx"]
        call("mutate", tx=tx, id=subjects[1], body=["add", ARG, 1])
        next_head = call("commit", tx=tx)["committed"]
        assert call("execute", id=subjects[1], args=[2])["result"] == 3
        assert call("begin", claims=[new_fence], error=True)["error"] == "claim_stale"
        assert call("claim", id=subjects[1], owner="stale-base", if_base=base,
                    request_id="stale-base", ttl_ms=1000, error=True)["error"] == "conflict"
        surviving = {key: takeover[key] for key in ("id", "owner", "claim")}
        assert call("begin", claims=[surviving])["base"] == next_head
