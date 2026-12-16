"""Distinguish persisted query results from published revisions after failures."""
from contextlib import closing, contextmanager
import json
from pathlib import Path
import signal
import sqlite3
import subprocess
import sys
import tempfile

cli, server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client, ARG


def run(*args, payload=""):
    p = subprocess.run([cli, *args], input=payload, text=True, capture_output=True,
                       check=True, timeout=30)
    return json.loads(p.stdout)


@contextmanager
def interrupted_server(db):
    client = Client(server, db, "--policy", "release")
    try:
        yield client.call
    finally:
        process = client.process
        process.kill()
        status = process.wait(timeout=10)
        process.stdin.close()
        process.stdout.close()
        assert status == -signal.SIGKILL, status


def state(db):
    with closing(sqlite3.connect(db)) as sql:
        assert sql.execute("PRAGMA integrity_check").fetchall() == [("ok",)]
        assert not sql.execute("PRAGMA foreign_key_check").fetchall()
        tables = ("snapshots", "bindings", "revisions", "edges", "roots")
        return [sql.execute("SELECT * FROM " + table + " ORDER BY 1,2").fetchall()
                for table in tables]


def stage(call, subject):
    tx = call("begin")["tx"]
    call("mutate", id=subject, tx=tx, body=["sub", ARG, -1])
    call("add_test", tx=tx, id="dd000000-0000-4000-8000-000000000001",
         subject=subject, args=[0], expected=1)
    return tx, call("verify", tx=tx, verbose=True)


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db, key = root / "program.sqlite", root / "worker.gckey"
    fixture = (Path(examples) / "release.json").read_text()
    subject = json.loads(fixture)["changes"][0]["args"]["id"]
    initial = run("apply", db, "--policy", "release", payload=fixture)
    run("cache", "keygen", key)
    export = ("cache", "export", db, root / "cas", "--sign", key, "--policy", "release")
    prior = run(*export)
    original = state(db)

    # Kill the child after verification, before any request to publish its edits.
    with interrupted_server(db) as call:
        lost, draft = stage(call, subject)
        assert draft["ok"] and draft["stats"]["test_executions"] == 3
        assert draft["snapshot"] != initial["snapshot"]
    assert state(db) == original
    assert run(*export)["manifest"] == prior["manifest"]

    with interrupted_server(db) as call:
        assert call("commit", tx=lost, error=True)["error"] == "transaction"
        tx, recovered = stage(call, subject)
        assert recovered["snapshot"] == draft["snapshot"] and recovered["results"] == draft["results"]
        assert recovered["stats"]["query_executions"] == 0
        # The root move follows all revision, edge and binding inserts. A
        # failure at this point must roll them back and preserve the draft.
        with closing(sqlite3.connect(db, isolation_level=None)) as sql:
            sql.execute("""CREATE TRIGGER reject_update BEFORE UPDATE ON roots
                           BEGIN SELECT RAISE(ABORT, 'publication fault'); END""")
            rejected = call("commit", tx=tx, error=True)
            assert rejected["error"] == "database" and "publication fault" in rejected["message"]
            assert state(db) == original
            assert run(*export)["manifest"] == prior["manifest"]
            sql.execute("DROP TRIGGER reject_update")
        assert call("history")["head"] == initial["committed"]
        published = call("commit", tx=tx)
        assert published["ok"] and published["stats"]["query_executions"] == 0
        assert published["snapshot"] == draft["snapshot"]
        # Kill the child as soon as the successful commit is acknowledged.

    assert state(db) != original
    history = run("call", db, "graph.history")
    assert history["items"] == [published["committed"], initial["committed"], 1]
    result = run("verify", db, "--policy", "release", "--verbose")
    assert result["results"] == draft["results"] and result["stats"]["query_executions"] == 0
    assert run(*export)["records"] == prior["records"] + 1
    assert run(*export, "--snapshot", str(initial["committed"]))["manifest"] == prior["manifest"]
