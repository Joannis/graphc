"""Exercise upgrades using the actual release program and verification cache."""
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

cli, source = sys.argv[1:]


def command(*args, payload=None, success=True):
    p = subprocess.run([cli, *args], input=payload, text=True, capture_output=True, timeout=40)
    assert p.returncode == (0 if success else 1), p
    return json.loads(p.stdout if success else p.stderr)


formats = command("version")


def bindings(db):
    with closing(sqlite3.connect(db)) as conn:
        assert conn.execute("PRAGMA application_id").fetchone()[0] == 0x47524331
        assert conn.execute("PRAGMA user_version").fetchone()[0] == formats["store_schema"] == 8
        assert conn.execute("PRAGMA integrity_check").fetchall() == [("ok",)]
        assert not conn.execute("PRAGMA foreign_key_check").fetchall()
        return conn.execute("SELECT snapshot, node, revision, metadata FROM bindings "
                            "ORDER BY snapshot, node").fetchall()


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "old.sqlite"
    program = command("apply", db, "--policy", "release", payload=Path(source).read_text())
    branch = command("call", db, "graph.branch", payload='{"name":"old"}')
    assert branch["commit"] == program["committed"]
    saved = bindings(db)
    # The six-node release snapshot from the original schema-3 compiler.
    assert program["snapshot"] == "2b766e7ccec428d85c2e9598bb1ca94089b1f16ad4fe2675bb1986aa1b52650a"
    # Schema 7 predates coordination. Migration keeps the graph intact.
    with closing(sqlite3.connect(db)) as conn:
        conn.executescript("DROP TABLE graph_claims; DROP TABLE graph_claim_requests; "
                           "PRAGMA user_version=7;")
    assert command("call", db, "graph.history")["head"] == branch["commit"]
    assert bindings(db) == saved
    with closing(sqlite3.connect(db)) as conn:
        for table in ("graph_claims", "graph_claim_requests"):
            assert conn.execute(f"SELECT count(*) FROM {table}").fetchone() == (0,)
    # Schema 1 predates the query table. Program and opaque blobs must survive.
    with closing(sqlite3.connect(db)) as conn:
        conn.executescript("DROP TABLE graph_claims; DROP TABLE graph_claim_requests; "
                           "DROP TABLE merge_parents; DROP TABLE result_index; "
                           "DROP TABLE query_results; DROP TABLE origins; "
                           "DROP TABLE snapshot_pages; DROP TABLE binding_pages; "
                           "DROP TABLE page_notes; PRAGMA user_version=1;")
        blobs = conn.execute("SELECT hash FROM blobs ORDER BY hash").fetchall()
    after = command("verify", db, "--policy", "release")
    assert after["ok"] and after["snapshot"] == program["snapshot"]
    assert after["stats"]["test_executions"] == 2 and after["stats"]["solver_checks"] == 2
    assert bindings(db) == saved
    # Schema 5 has legacy metadata objects and single-parent histories.
    with closing(sqlite3.connect(db)) as conn:
        conn.executescript("DROP TABLE merge_parents; PRAGMA user_version=5;")
    history = command("call", db, "graph.history", payload='{"verbose":true}')
    assert history["merge_parents"] == [] and history["head"] == branch["commit"]
    assert bindings(db) == saved
    # Schema 6 predates GCV2. The upgrade retains every existing binding and hash.
    with closing(sqlite3.connect(db)) as conn:
        conn.execute("PRAGMA user_version=6")
    assert command("call", db, "graph.history")["head"] == branch["commit"]
    assert bindings(db) == saved
    # Schema 2 has query results but no signing worker column.
    with closing(sqlite3.connect(db)) as conn:
        assert conn.execute("SELECT hash FROM blobs ORDER BY hash").fetchall() == blobs
        conn.executescript("ALTER TABLE query_results DROP COLUMN worker; PRAGMA user_version=2;")
        entries = conn.execute("SELECT query_hash, input_hash, output_hash FROM query_results "
                               "ORDER BY seq").fetchall()
    warm = command("verify", db, "--policy", "release")
    assert warm["ok"] and warm["snapshot"] == program["snapshot"]
    assert warm["stats"]["query_executions"] == 0 and warm["stats"]["query_reused"] == len(entries)
    assert bindings(db) == saved
    assert command("call", db, "graph.history", payload='{"branch":"old"}')["head"] == branch["commit"]
    with closing(sqlite3.connect(db)) as conn:
        assert conn.execute("SELECT query_hash, input_hash, output_hash FROM query_results "
                            "WHERE worker IS NULL ORDER BY seq").fetchall() == entries

    other = Path(work) / "unrelated.sqlite"
    with closing(sqlite3.connect(other)) as conn:
        conn.executescript("CREATE TABLE unrelated(n INTEGER); INSERT INTO unrelated VALUES(42);")
    unchanged = other.read_bytes()
    failure = command("call", other, "graph.history", success=False)
    assert failure["error"] == "schema" and other.read_bytes() == unchanged
