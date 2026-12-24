"""Check opt-in trust, atomicity, compatibility and independent worker stores."""
from pathlib import Path
import json
import sqlite3
import subprocess
import sys
import tempfile

cli, fixture = sys.argv[1:]
example = Path(fixture).read_text()
fn = json.loads(example)["changes"][0]["args"]["id"]


def run(*args, payload="", error=None):
    cmd = subprocess.run([cli, *args], input=payload, text=True, capture_output=True,
                         timeout=30)
    assert cmd.returncode == (1 if error else 0), cmd
    result = json.loads(cmd.stderr if error else cmd.stdout)
    if error:
        assert result["error"] == error, result
    return result


def scalar(db, sql):
    connection = sqlite3.connect(db)
    try:
        return connection.execute(sql).fetchone()[0]
    finally:
        connection.close()


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    producer, consumer, remote = root / "p.sqlite", root / "c.sqlite", root / "objects"
    key = root / "private.gckey"
    pin = run("cache", "keygen", key)["worker"]
    assert key.stat().st_mode & 0o777 == 0o600
    run("cache", "keygen", key, error="cache_io")
    other = run("cache", "keygen", root / "other.gckey")["worker"]
    source = run("apply", producer, payload=example)
    # A failed draft leaves local cache entries, which must stay private.
    bad = {"changes": [{"op": "graph.mutate", "args": {"id": fn, "body": 20}}]}
    assert subprocess.run([cli, "apply", producer], input=json.dumps(bad), text=True,
                          capture_output=True).returncode == 2
    assert scalar(producer, "SELECT count(*) FROM query_results") > 6
    key.chmod(0o644)
    run("cache", "export", producer, remote, "--sign", key, error="signer")
    key.chmod(0o600)
    batch = run("cache", "export", producer, remote, "--sign", key)
    assert batch["worker"] == pin and batch["records"] == 6 and batch["version"] == 1, batch
    assert batch["snapshot"] == source["snapshot"]
    manifest = batch["manifest"]
    transfer = ("cache", "import", consumer, remote, manifest)

    # Filtering roots alone would also export compiled objects and proof evidence.
    # A consumer that opts into tests must reject the entire mixed batch.
    scope = "--tests-only"
    assert sum(scope in usage for usage in run("cache", "--help")["usage"]) == 2
    run(*transfer, "--trust", pin, scope, error="cache_scope")
    assert scalar(consumer, "SELECT count(*) FROM query_results") == 0
    assert scalar(consumer, "SELECT count(*) FROM blobs") == 0
    tests, fresh = root / "tests", root / "fresh.sqlite"
    send = ("cache", "export", producer, tests, "--sign", key)
    selected = run(*send, "--policy", "critical", scope)
    assert selected["tests_only"] and selected["records"] == 1
    assert selected["verified_policy"] == "critical" and selected["stats"]["query_executions"] == 0
    assert len(list(tests.iterdir())) == 3  # One observation, a page and a manifest.
    receive = ("cache", "import", fresh, tests, selected["manifest"], "--trust")
    run(*receive, other, scope, error="untrusted")
    run(*receive, pin, "--expect-snapshot", "0" * 64, scope, error="snapshot_mismatch")
    assert scalar(fresh, "SELECT count(*) FROM query_results") == 0
    receipt = run(*receive, pin, "--expect-snapshot", source["snapshot"], scope)
    assert receipt["tests_only"] and receipt["inserted"] == 1
    assert run(*receive, pin, scope)["inserted"] == 0
    run("cache", "export", fresh, tests, "--sign", key, scope, error="cache_origin")
    warm = run("apply", fresh, "--policy", "critical", payload=example)
    assert warm["ok"] and warm["snapshot"] == source["snapshot"]
    assert warm["stats"]["test_executions"] == 0 and warm["stats"]["test_reused"] == 1
    assert warm["stats"]["solver_checks"] == warm["stats"]["compilation_executions"] == 1
    run("cache", "export", fresh, tests, "--sign", key, scope, error="cache_origin")
    audited = run("verify", fresh, "--no-cache")
    assert audited["ok"] and audited["stats"]["test_executions"] == 1
    assert audited["stats"]["test_reused"] == 0

    # Capability recordings are valid local observations but excluded from CI reuse.
    replay = root / "replay.sqlite"
    sensor = Path(fixture).with_name("sensor.json").read_text()
    recorded = run("apply", replay, "--allow-spec-changes", payload=sensor)
    assert recorded["stats"]["external_replayed"] == 1
    empty = root / "empty"
    replay_export = ("cache", "export", replay, empty, "--sign", key)
    skipped = run(*replay_export, scope)
    assert skipped["records"] == skipped["bytes"] == 0 and "manifest" not in skipped
    assert not list(empty.glob("*"))
    run("cache", "clear", replay, "--all")
    assert run(*replay_export, scope)["records"] == 0
    denied = subprocess.run([cli, *replay_export, "--policy", "default", scope],
                            capture_output=True, text=True, timeout=30)
    assert denied.returncode == 2 and not json.loads(denied.stdout)["ok"]
    assert not list(empty.glob("*"))

    run(*transfer, error="usage")
    run(*transfer, "--trust", other, error="untrusted")
    assert scalar(consumer, "SELECT count(*) FROM query_results") == 0
    # Corrupt the *last* record, exercising rollback of earlier good records.
    ordered = sqlite3.connect(producer)
    rows = ordered.execute("SELECT query_hash,output_hash FROM query_results ORDER BY query_hash")
    victim = [remote / blob for _, blob in rows if (remote / blob).exists()][-1]
    ordered.close()
    original = victim.read_bytes()
    victim.write_bytes(original + b"bad")
    run(*transfer, "--trust", pin, error="cache_digest")
    assert scalar(consumer, "SELECT count(*) FROM blobs") == 0
    assert scalar(consumer, "SELECT count(*) FROM query_results") == 0
    victim.unlink()
    real = root / "outside"
    real.write_bytes(original)
    victim.symlink_to(real)
    run(*transfer, "--trust", pin, error="cache_io")
    victim.unlink()
    victim.write_bytes(original)
    assert run(*transfer, "--trust", pin)["inserted"] == 6
    assert run(*transfer, "--trust", pin)["inserted"] == 0
    assert scalar(consumer, "SELECT count(*) FROM bindings") == 0
    assert scalar(consumer, "SELECT DISTINCT worker FROM query_results") == pin
    accepted = run("apply", consumer, "--policy", "critical", payload=example)
    assert accepted["snapshot"] == source["snapshot"]
    assert accepted["stats"]["query_executions"] == 0, accepted
    assert accepted["stats"]["query_reused"] == 6
    call = run("call", consumer, "graph.execute", payload=json.dumps({"id": fn, "args": [41]}))
    assert call["stats"]["query_executions"] == 0 and call["result"] == 42
    run("cache", "export", consumer, remote, "--sign", key, error="cache_origin")
    # Changed target options and execution limits require fresh evidence.
    optimized = run("call", consumer, "graph.verify", "-O2")
    assert optimized["stats"]["test_executions"] == optimized["stats"]["compilation_executions"] == 1
    assert optimized["stats"]["solver_checks"] == 0
    runtime = run("call", consumer, "graph.verify", "--timeout-ms", "12000")
    assert runtime["stats"]["test_executions"] == 1 and runtime["stats"]["compilation_executions"] == 0
    # New body, equivalent behavior, independently checked by the consumer.
    edit = {"changes": [{"op": "graph.mutate", "args": {
        "id": fn, "body": ["sub", ["arg", 0], -1]}}]}
    changed = run("apply", consumer, payload=json.dumps(edit))
    assert changed["stats"]["test_executions"] == changed["stats"]["solver_checks"] == 1
    assert changed["stats"]["compilation_executions"] == 1
    assert run("verify", consumer, "--no-cache")["ok"] and changed["ok"]
    run("cache", "clear", consumer, error="usage")
    assert run("cache", "clear", consumer, "--all")["removed"] > 6
    rebuilt = run("verify", consumer)
    assert rebuilt["snapshot"] == changed["snapshot"]
    assert rebuilt["stats"]["query_reused"] == 0 and rebuilt["stats"]["query_executions"] == 6

    # A schema 2 store migrates existing local records without changing the graph.
    db = sqlite3.connect(producer)
    db.executescript("ALTER TABLE query_results DROP COLUMN worker; PRAGMA user_version=2;")
    db.close()
    assert run("verify", producer)["stats"]["query_executions"] == 0
    assert scalar(producer, "PRAGMA user_version") == 7
