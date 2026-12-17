"""Follow occurrences through review, extraction, archives and repeated merges."""

import argparse
import json
import sqlite3
import subprocess
import sys
import tempfile
from contextlib import closing
from pathlib import Path
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import ARG, Client, function

FN = "b1000000-0000-4000-8000-000000000001"
OTHER = "b1000000-0000-4000-8000-000000000002"
SCALE = ["mul", ARG, 2]
BODY = ["add", SCALE, 0]


def ids(call, node=FN, **view):
    rows = call("expressions", id=node, **view)["items"]
    sites = {item["path"]: item["expression_id"] for item in rows}
    assert len(set(sites.values())) == len(rows)
    assert all(UUID(uid).version == 8 for uid in sites.values())
    return sites


def edit(uid, body):
    return {"expression_id": uid, "body": body}


def replace(call, tx, uid, body):
    rev = call("query", id=FN, tx=tx, fields=[])["revision"]
    return call("mutate", id=FN, tx=tx, if_revision=rev, edits=[edit(uid, body)])


def seed(call):
    tx = call("begin")["tx"]
    for node in [FN, OTHER]:
        call("create", tx=tx, id=node, kind="function", payload=function(BODY))
    test = call("add_test", tx=tx, subject=FN, args=[0], expected=0)
    initial = ids(call, tx=tx)
    # RFC 0042 assignment version 1. Independent stores and platforms must agree.
    assert initial["/1/2"] == "746ebc40-69c2-8376-8a8a-6abad51068fd"
    assert set(initial.values()).isdisjoint(ids(call, OTHER, tx=tx).values())
    added = call("diff", tx=tx, id=FN)
    assert added["total"] == len(initial)
    assert all(row["changes"] == ["added"] and "before" not in row for row in added["items"])
    assert call("diff", tx=tx, id=test["id"], error=True)["error"] == "type"
    absent = "b1000000-0000-4000-8000-000000000003"
    assert call("diff", tx=tx, id=absent, error=True)["error"] == "missing_node"
    first = call("commit", tx=tx)["committed"]
    return first, initial


def selectors(call, initial):
    tx = call("begin")["tx"]
    uid = initial["/1"]
    other = ids(call, OTHER)["/1"]
    rev = call("query", id=FN, fields=[])["revision"]
    for fields, reason in [
        ({"path": "/1", "expression_id": uid}, "field"),
        ({"site": 2, "expression_id": uid}, "field"),
        ({"expression_id": other}, "path"),
        ({"expression_id": "not-a-uuid"}, "identity"),
    ]:
        assert call("expressions", id=FN, tx=tx, error=True, **fields)["error"] == reason
    for changes, reason in [
        ([edit(uid, 1), {"path": "/1", "body": 2}], "path"),
        ([edit(initial["/1/1"], 3), edit(uid, 4)], "path"),
        ([edit(uid, 3) | {"path": "/1"}], "field"),
        ([edit(other, 3)], "path"),
        ([edit("$named", 3)], "identity"),
        ([edit(initial["/1/2"], False)], "type"),
    ]:
        invalid = call("mutate", tx=tx, id=FN, if_revision=rev, edits=changes, error=True)
        assert invalid["error"] == reason, invalid
    assert call("mutate", tx=tx, id=FN, edits=[edit(uid, 2)], error=True)["error"] == "field"
    assert call("diff", tx=tx)["total"] == 0
    assert call("diff", tx=tx, id=FN)["total"] == 0
    assert ids(call, tx=tx) == initial
    call("abort", tx=tx)


def review(call, initial):
    rev = call("query", id=FN, fields=[])["revision"]
    # Move the old tree under a new operator, then address its original sites.
    wrapped = ["sub", BODY, 0]
    changes = [
        {
            "op": "graph.mutate",
            "args": {
                "id": "$f",
                "if_revision": rev,
                "edits": [edit(initial[""], wrapped)],
            },
        }
    ]
    batch = {"changes": changes, "refs": {"f": FN}}
    plan = call("preview", **batch)
    assert call("preview", **batch)["review"] == plan["review"]
    assert ids(call) == initial
    tx = call("begin")["tx"]
    staged = call("stage_review", tx=tx, review=plan["review"])
    assert staged["snapshot"] == plan["snapshot"]
    moved = ids(call, tx=tx)
    assert moved[""] == "1cb481fe-9062-83b6-aa85-890b7a6f5a0d"
    assert all(moved["/1" + path] == uid for path, uid in initial.items())
    delta = call("diff", tx=tx, id=FN)
    assert delta["total"] == len(moved) and delta["previous"] == rev
    rows = delta["items"]
    assert [row["expression_id"] for row in rows] == sorted(moved.values())
    page = call("diff", tx=tx, id=FN, limit=3)
    tail = call("diff", tx=tx, id=FN, offset=page["next"])
    assert page["items"] + tail["items"] == rows
    for row in rows:
        if "before" in row:
            assert row["changes"] == ["moved"]
            assert row["after"]["path"] == "/1" + row["before"]["path"]
        else:
            assert row["changes"] == ["added"]
    old = call(
        "mutate",
        tx=tx,
        id=FN,
        if_revision=rev,
        edits=[edit(initial["/1/2"], 3)],
        error=True,
    )
    assert old["error"] == "conflict"
    call("abort", tx=tx)

    # Replaying the same review in another fork must reproduce the new IDs.
    tx = call("begin")["tx"]
    call("batch", tx=tx, if_review=plan["review"], **batch)
    assert ids(call, tx=tx) == moved
    metadata = {"name": "renamed", "expression_ids": ["user data"]}
    call("mutate", tx=tx, id=FN, metadata=metadata)
    assert call("query", id=FN, tx=tx, fields=["metadata"])["metadata"] == metadata
    assert ids(call, tx=tx) == moved
    published = call("commit", tx=tx)["committed"]
    assert call("diff", id=FN, snapshot=published, **{"from": delta["base"]})["items"] == rows
    removed = call("diff", id=FN, snapshot=1, **{"from": published})
    assert removed["total"] == len(moved)
    assert all(row["changes"] == ["removed"] and "after" not in row for row in removed["items"])
    return moved


def extract(call, original, moved):
    tx = call("begin")["tx"]
    uid = original["/1"]
    info = call("expressions", id=FN, expression_id=uid, verbose=True, depth=0)
    assert info["body"] == SCALE and info["items"][0]["path"] == "/1/1"
    request = {"tx": tx, "id": FN, "name": "scale", "if_revision": info["revision"]}
    assert call("extract", **request, error=True)["error"] == "field"
    assert call("extract", **request, path="", expression_id=uid, error=True)["error"] == "field"
    plan = call("extract", **request, expression_id=uid, preview=True)
    assert ids(call, tx=tx) == moved
    helper = plan["helper"]["id"]
    result = call("extract", **request, expression_id=uid, helper_id=helper)
    assert result["snapshot"] == plan["snapshot"]
    assert ids(call, tx=tx)["/1/1"] == uid
    assert set(ids(call, helper, tx=tx).values()).isdisjoint(moved.values())
    retired = original["/1/2"]
    assert call("expressions", id=FN, tx=tx, expression_id=retired, error=True)["error"] == "path"
    assert call("execute", id=FN, tx=tx, args=[21])["result"] == 42
    call("abort", tx=tx)


def rebind(call, initial):
    # Restore the same bytes after removing a subtree. The semantic cache
    # remains valid. A review of the retired identities must be rejected.
    tx = call("begin")["tx"]
    rev = call("query", id=FN, fields=[])["revision"]
    changes = [
        {
            "op": "graph.mutate",
            "args": {
                "id": FN,
                "if_revision": rev,
                "edits": [{"path": "/1/1/2", "body": 9}],
            },
        }
    ]
    pin = call("preview", tx=tx, changes=changes)["review"]
    replace(call, tx, initial["/1"], 8)
    edited = replace(call, tx, initial["/1"], SCALE)
    assert edited["revision"] == rev
    assert ids(call, tx=tx)["/1/1/2"] != initial["/1/2"]
    delta = call("diff", tx=tx)
    assert delta["items"][0]["changes"] == ["expression_ids"], delta
    details = call("diff", id=FN, tx=tx)
    assert details["previous"] == details["revision"] == rev
    changed = {row["expression_id"]: row["changes"] for row in details["items"]}
    assert changed[initial["/1"]] == ["operands"]
    assert changed[initial["/1/2"]] == ["removed"]
    assert call("stage_review", tx=tx, review=pin, error=True)["error"] == "conflict"
    assert call("verify", tx=tx)["stats"]["query_executions"] == 0
    call("abort", tx=tx)


def transfer(binary, db, root, moved):
    def command(*args):
        return json.loads(subprocess.check_output([binary / "graphc", "snapshot", *args]))

    source, dest = root / "graph.gcs", root / "new.sqlite"
    report = command("export", db, source)
    assert source.read_bytes().startswith(b"GCS\x02")
    consumed = command("import", dest, source, "--expect", report["archive"])
    assert consumed["snapshot"] == report["snapshot"]
    with Client(binary / "graph-mcp", dest, "--no-cache") as other:
        assert ids(other.call) == moved
        assert other.call("execute", id=FN, args=[21])["result"] == 42
    assert command("export", dest, root / "copy.gcs")["archive"] == report["archive"]
    # Damage a *historical* binding while leaving the current view intact.
    # Both the lightweight history query and full snapshot reads must reject it.
    with Client(binary / "graph-mcp", dest) as other:
        tx = other.call("begin")["tx"]
        other.call("commit", tx=tx)
    with closing(sqlite3.connect(dest)) as store, store:
        snapshot, note = store.execute(
            "SELECT snapshot, metadata FROM bindings WHERE node=? ORDER BY snapshot LIMIT 1",
            (FN,),
        ).fetchone()
        damaged = note[:-1] + (b"0" if note[-1:] != b"0" else b"1")
        store.execute(
            "UPDATE bindings SET metadata=? WHERE snapshot=? AND node=?",
            (damaged, snapshot, FN),
        )
    with Client(binary / "graph-mcp", dest) as other:
        assert ids(other.call) == moved
        assert other.call("history", id=FN, error=True)["error"] == "encoding"
        assert (
            other.call("expressions", id=FN, snapshot=snapshot, error=True)["error"] == "encoding"
        )


def repeated(call, initial, base):
    # Repeated changes to one site on the source must compare with the
    # previously integrated source commit, including inside the same draft.
    call("branch", name="work", snapshot=base)
    call("branch", name="target", snapshot=base)

    def advance(value):
        tx = call("begin", branch="work")["tx"]
        replace(call, tx, initial["/1/2"], value)
        delta = call("diff", tx=tx, id=FN)
        assert delta["total"] == 1
        row = delta["items"][0]
        assert row["changes"] == ["operation"]
        assert row["expression_id"] == initial["/1/2"]
        assert row["after"] == {"path": "/1/2", "operation": "integer", "value": value}
        return call("commit", tx=tx)["committed"]

    first = advance(3)
    tx = call("begin", branch="target")["tx"]
    replace(call, tx, initial["/2"], ["mul", ARG, 2])
    assert call("merge", tx=tx, source="work", if_source=first)["base"] == base
    second = advance(4)
    assert call("merge", tx=tx, source="work", if_source=second)["base"] == first
    # Edit after merging to exercise Transaction::fork copying the parent set.
    call("mutate", tx=tx, id=FN, name="combined")
    head = call("commit", tx=tx)["committed"]
    hist = call("history", branch="target", verbose=True)
    assert hist["merge_parents"] == [first, second]
    assert hist["items"][:2] == [head, base]
    last = advance(5)
    tx = call("begin", branch="target")["tx"]
    merged = call("merge", tx=tx, source="work", if_source=last)
    assert merged["base"] == second and merged["staged"] == 1
    assert call("merge", tx=tx, source="work")["staged"] == 0
    assert call("execute", tx=tx, id=FN, args=[6])["result"] == 42
    assert ids(call, tx=tx)["/1/2"] == initial["/1/2"]
    call("commit", tx=tx)
    assert call("history", branch="target", verbose=True)["merge_parents"] == [last]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    binary = parser.parse_args().bin
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        db = root / "ids.sqlite"
        server = binary / "graph-mcp"
        with Client(server, db, "--structured-only") as agent:
            base, original = seed(agent.call)
            selectors(agent.call, original)
            moved = review(agent.call, original)
        with Client(server, db) as agent:
            assert ids(agent.call) == moved
            assert ids(agent.call, snapshot=base) == original
            extract(agent.call, original, moved)
            rebind(agent.call, original)
            repeated(agent.call, original, base)
        transfer(binary, db, root, moved)


if __name__ == "__main__":
    main()
