"""Merge independent expression edits and check the staged program through MCP."""

import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import ARG, Client, function

LEFT, RIGHT, ROOT, PAIR, GUARD, ZERO, LOOKUP, CALL, SUB, BIND, FIELD, ITEM = (
    f"6d000000-0000-4000-8000-{i:012d}" for i in range(12)
)
DOUBLE = ["mul", ARG, 2]
SUM = ["add", DOUBLE, DOUBLE]


def literal(x, y):
    return ["literal", {"array": "i64", "length": 2}, [x, y]]


def record(**fields):
    return ["record", fields]


def seed(call):
    tx = call("begin")["tx"]
    bodies = {
        LEFT: ["mul", ARG, 4],
        RIGHT: ["mul", ARG, 7],
        ROOT: SUM,
        PAIR: [
            "let",
            record(x=1, y=1),
            ["add", ["field", ["local", 0], "x"], ["field", ["local", 0], "y"]],
        ],
        GUARD: ["assert", ["gt", ARG, 0], DOUBLE],
        ZERO: ["mul", 0, 0],
        LOOKUP: ["at", literal(1, 2), 0],
        CALL: ["call", LEFT, DOUBLE],
        SUB: ["sub", ARG, 2],
        BIND: ["let", 1, 42],
        FIELD: ["field", record(x=1, y=2), "x"],
        ITEM: ["at", ["array", 3, 4, 5], 0],
    }
    for node, body in bodies.items():
        call("create", tx=tx, id=node, kind="function", payload=function(body))
    for node in (ROOT, ZERO):
        call("add_test", tx=tx, subject=node, args=[0], expected=0)
    return call("commit", tx=tx)["committed"]


def sites(call, node, **view):
    rows = call("expressions", id=node, **view)["items"]
    return {row["path"]: row["expression_id"] for row in rows}


def replace(call, tx, node, path, body):
    site = call("expressions", tx=tx, id=node, path=path, depth=0)
    edit = {"expression_id": site["items"][0]["expression_id"], "body": body}
    call("mutate", tx=tx, id=node, if_revision=site["revision"], edits=[edit])


def combine(call, base):
    # Equal subtrees are different sites. Each branch introduces its own call.
    original = sites(call, ROOT)
    assert original["/1"] != original["/2"]
    call("branch", name="right")
    tx = call("begin", branch="right")["tx"]
    replace(call, tx, ROOT, "/2", ["call", RIGHT, ARG])
    replace(call, tx, PAIR, "/1/1/y", 3)
    previous = call("commit", tx=tx)
    tx = call("begin", branch="right")["tx"]
    call("mutate", tx=tx, id=LEFT, name="renamed")
    source = call("commit", tx=tx)
    assert previous["snapshot"] == source["snapshot"]

    call("branch", name="left")
    tx = call("begin", branch="left")["tx"]
    replace(call, tx, ROOT, "/1", ["call", LEFT, ARG])
    replace(call, tx, LEFT, "/2", 5)
    call("mutate", tx=tx, id=LEFT, metadata={"factor": 5})
    call("commit", tx=tx)

    tx = call("begin", branch="left")["tx"]
    replace(call, tx, PAIR, "/1/1/x", 2)
    before = call("diff", tx=tx)
    stale = call("merge", tx=tx, source="right", if_source=previous["committed"], error=True)
    assert stale["error"] == "conflict" and call("diff", tx=tx) == before
    result = call("merge", tx=tx, source="right", if_source=source["committed"])
    assert result["base"] == base and result["staged"] == 3
    merged = call("query", tx=tx, id=ROOT, fields=["body", "dependencies"])
    assert merged["body"] == ["add", ["call", LEFT, ARG], ["call", RIGHT, ARG]]
    assert merged["dependencies"] == [
        {"kind": "implementation", "target": target} for target in (LEFT, RIGHT)
    ]
    notes = call("query", tx=tx, id=LEFT, fields=["metadata"])["metadata"]
    assert notes == {"name": "renamed", "factor": 5}
    assert call("execute", tx=tx, id=PAIR, args=[0])["result"] == 5
    ids = sites(call, ROOT, tx=tx)
    assert ids[""] == original[""]
    for branch, prefix in (("left", "/1"), ("right", "/2")):
        for path, uid in sites(call, ROOT, branch=branch).items():
            if path.startswith(prefix):
                assert ids[path] == uid
    check = call("verify", tx=tx)
    assert check["stats"]["test_executions"] == 1
    published = call("commit", tx=tx)
    assert published["stats"]["query_executions"] == 0
    assert sites(call, ROOT, snapshot=base) == original
    return ids


def compare(call, fresh, ids):
    # Reopen the merged branch. Both parent programs were already cached.
    assert sites(call, ROOT, branch="left") == sites(fresh, ROOT, branch="left") == ids
    for operation, options in [
        ("compile", {"id": ROOT}),
        ("verify", {"verbose": True}),
        ("execute", {"id": ROOT, "inputs": [[-5], [0], [11]]}),
    ]:
        warm = call(operation, branch="left", **options)
        cold = fresh(operation, branch="left", **options)
        assert warm.pop("stats")["query_executions"] == 0
        stats = cold.pop("stats")
        assert stats["query_reused"] == 0 and stats["query_executions"] > 0
        if operation == "compile":
            assert warm.pop("persisted") and not cold.pop("persisted")
        if operation == "execute":
            assert warm["results"] == [-60, 0, 132]
        assert warm == cold, (warm, cold)


def conflicts(call):
    for branch, node, theirs, ours, location in [
        ("same-site", ROOT, ("/1/2", 8), ("/1/2", 9), "/1/2"),
        ("removed", ROOT, ("/1", 0), ("/1/2", 9), "/1"),
        ("binder", ROOT, ("", ["let", 3, SUM]), ("/1/2", 9), ""),
        ("literal", LOOKUP, ("/1", literal(3, 2)), ("/1", literal(1, 4)), "/1"),
        ("callee", CALL, ("", ["call", RIGHT, DOUBLE]), ("/2/2", 9), ""),
        ("field-removed", FIELD, ("/1", record(x=1)), ("/1/1/y", 9), "/1/1/y"),
        ("field-added", FIELD, ("/1", record(x=1, y=2, z=3)), ("/1", record(x=1, y=2, z=4)), "/1"),
        ("item-removed", ITEM, ("/1", ["array", 3, 5]), ("/1/2", 9), "/1/2"),
        ("ambiguous", ITEM, ("/1", ["array", 3, 4, 4, 5]), ("/1/2", 9), "/1"),
    ]:
        call("branch", name=branch)
        tx = call("begin", branch=branch)["tx"]
        # This independent change sorts before the conflict. Nothing may escape.
        call("mutate", tx=tx, id=LEFT, name="source only")
        replace(call, tx, node, *theirs)
        head = call("commit", tx=tx)
        tx = call("begin")["tx"]
        replace(call, tx, node, *ours)
        before = call("diff", tx=tx)
        result = call("merge", tx=tx, source=branch, error=True)
        assert result["source_commit"] == head["committed"]
        assert result["count"] == 1 and result["conflicts"] == [node]
        detail = result["conflict_details"][0]
        assert detail["id"] == node and detail["path"] == location and detail["reason"], detail
        assert detail["expression_id"] == sites(call, node)[detail["path"]]
        if branch == "field-added":
            assert detail["label"] == "z"
        assert call("diff", tx=tx) == before
        assert call("query", tx=tx, id=LEFT) == call("query", id=LEFT)
        call("abort", tx=tx)

    # An explicit null is an edit to a previously absent key.
    call("branch", name="notes")
    tx = call("begin", branch="notes")["tx"]
    call("mutate", tx=tx, id=ROOT, metadata={"review": None})
    call("commit", tx=tx)
    tx = call("begin")["tx"]
    call("mutate", tx=tx, id=ROOT, metadata={"review": "pending"})
    assert call("merge", tx=tx, source="notes", error=True)["conflicts"] == [ROOT]
    assert call("query", tx=tx, id=ROOT, fields=["metadata"])["metadata"]["review"] == "pending"
    call("abort", tx=tx)


def compatible(call, fresh):
    # A moved expression should receive the concurrent edit, even when its old
    # path now points at a different, type-compatible operand.
    edited = ["add", ["mul", ARG, 4], DOUBLE]
    for name, node, source, target, expected, destination in [
        ("identical", ROOT, ("/1/2", 4), ("/1/2", 4), edited, "/1/2"),
        ("wrapper", ROOT, ("", ["mul", SUM, 3]), ("/1/2", 4), ["mul", edited, 3], "/1/1/2"),
        ("reorder", SUB, ("", ["sub", 2, ARG]), ("/2", 4), ["sub", 4, ARG], "/1"),
        (
            "fields",
            FIELD,
            ("/1", record(x=1, y=2, z=3)),
            ("/1", record(x=1, y=2, w=4)),
            ["field", record(x=1, y=2, z=3, w=4), "x"],
            "/1",
        ),
        (
            "drop-field",
            FIELD,
            ("/1", record(x=1)),
            ("/1/1/x", 8),
            ["field", record(x=8), "x"],
            "/1/1/x",
        ),
        (
            "prepend",
            ITEM,
            ("/1", ["array", 2, 3, 4, 5]),
            ("/1/2", 9),
            ["at", ["array", 2, 3, 9, 5], 0],
            "/1/3",
        ),
        (
            "drop-item",
            ITEM,
            ("/1", ["array", 4, 5]),
            ("/1/2", 9),
            ["at", ["array", 9, 5], 0],
            "/1/1",
        ),
    ]:
        call("branch", name=name)
        tx = call("begin", branch=name)["tx"]
        replace(call, tx, node, *source)
        call("commit", tx=tx)
        tx = call("begin")["tx"]
        replace(call, tx, node, *target)
        uid = sites(call, node, tx=tx)[target[0]]
        merged = call("merge", tx=tx, source=name)
        assert merged["staged"] == (0 if name == "identical" else 1)
        assert call("query", tx=tx, id=node, fields=["body"])["body"] == expected
        selected = call("expressions", tx=tx, id=node, expression_id=uid, depth=0)
        assert selected["items"][0]["path"] == destination
        call("abort", tx=tx)
        if name in ("wrapper", "reorder"):
            # The candidate, base and both parents must all have wrapping
            # arithmetic. Count the checks even when they came from cache.
            assert merged["staging_stats"]["query_reused"] >= 3, merged
            tx = fresh("begin")["tx"]
            replace(fresh, tx, node, *target)
            cold = fresh("merge", tx=tx, source=name)["staging_stats"]
            assert cold["query_reused"] == 0 and cold["verification_executions"] >= 4, cold
            assert fresh("query", tx=tx, id=node, fields=["body"])["body"] == expected
            fresh("abort", tx=tx)


def wrappers(call, base):
    # One side removes a strict wrapper. Changes to the surviving occurrence
    # can follow it, but a change in the discarded operand must conflict.
    wrapped = ["mul", SUM, 3]
    call("branch", name="wrapped", snapshot=base)
    tx = call("begin", branch="wrapped")["tx"]
    replace(call, tx, ROOT, "", wrapped)
    head = call("commit", tx=tx)["committed"]
    call("branch", name="unwrapped", snapshot=head)
    tx = call("begin", branch="unwrapped")["tx"]
    replace(call, tx, ROOT, "", SUM)
    call("commit", tx=tx)
    tx = call("begin", branch="wrapped")["tx"]
    replace(call, tx, ROOT, "/1/2/2", 7)
    uid = sites(call, ROOT, tx=tx)["/1/2/2"]
    call("merge", tx=tx, source="unwrapped")
    assert sites(call, ROOT, tx=tx)["/2/2"] == uid
    assert call("execute", tx=tx, id=ROOT, args=[3])["result"] == 27
    call("abort", tx=tx)
    tx = call("begin", branch="wrapped")["tx"]
    replace(call, tx, ROOT, "/2", 4)
    assert call("merge", tx=tx, source="unwrapped", error=True)["conflicts"] == [ROOT]
    call("abort", tx=tx)

    # Both sides promote the same child and then edit separate operands.
    tx = call("begin", branch="unwrapped")["tx"]
    replace(call, tx, ROOT, "/2/2", 7)
    call("commit", tx=tx)
    tx = call("begin", branch="wrapped")["tx"]
    replace(call, tx, ROOT, "", SUM)
    replace(call, tx, ROOT, "/1/2", 5)
    call("merge", tx=tx, source="unwrapped")
    assert call("execute", tx=tx, id=ROOT, args=[3])["result"] == 36
    call("abort", tx=tx)

    # Two independent editors insert the very same wrapper, then edit
    # different descendants of the original occurrence.
    call("branch", name="agreed", snapshot=base)
    tx = call("begin", branch="agreed")["tx"]
    replace(call, tx, ROOT, "", wrapped)
    replace(call, tx, ROOT, "/1/2/2", 5)
    call("commit", tx=tx)
    for factor in [3, 4]:
        tx = call("begin")["tx"]
        replace(call, tx, ROOT, "", ["mul", SUM, factor])
        replace(call, tx, ROOT, "/1/1/2", 7)
        if factor == 3:
            call("merge", tx=tx, source="agreed")
            assert call("execute", tx=tx, id=ROOT, args=[3])["result"] == 108
        else:
            assert call("merge", tx=tx, source="agreed", error=True)["conflicts"] == [ROOT]
        call("abort", tx=tx)


def restored_body(call):
    # Returning to the original body can hide the retirement of a descendant.
    original = call("branch", name="restore")
    tx = call("begin", branch="restore")["tx"]
    replace(call, tx, ROOT, "/1", 0)
    replace(call, tx, ROOT, "/1", DOUBLE)
    assert call("commit", tx=tx)["snapshot"] == original["snapshot"]
    prior = sites(call, ROOT)["/1/2"]
    restored = sites(call, ROOT, branch="restore")["/1/2"]
    assert prior != restored
    tx = call("begin")["tx"]
    replace(call, tx, ROOT, "/1/2", 4)
    result = call("merge", tx=tx, source="restore", error=True)
    assert result["conflict_details"][0]["expression_id"] == prior
    call("abort", tx=tx)
    tx = call("begin")["tx"]
    replace(call, tx, ROOT, "/2/2", 4)
    call("merge", tx=tx, source="restore")
    assert sites(call, ROOT, tx=tx)["/1/2"] == restored
    call("abort", tx=tx)


def guarded_move(call):
    # The addition is integer arithmetic in all three input views. Only the
    # combined layout changes make the reordered operation capable of failing.
    def scalar(name):
        return {"format": "graphc.type/1", "layout": name}

    def layout(target):
        return {"format": "graphc.type/2", "layout": {"record": {"v": {"ref": target}}}}

    def field(i):
        return ["field", ["arg", i], "v"]

    tx = call("begin")["tx"]
    a = call("create", tx=tx, kind="type", payload=scalar("i64"))["id"]
    b = call("create", tx=tx, kind="type", payload=scalar("i64"))["id"]
    point = call("create", tx=tx, kind="type", payload=layout(a))["id"]
    payload = {
        "interface": {"params": [{"ref": point}] * 3, "result": "i64"},
        "effects": [],
        "body": ["cast", "i64", ["add", field(0), field(1)]],
    }
    node = call("create", tx=tx, kind="function", payload=payload)["id"]
    call("commit", tx=tx)
    addition = sites(call, node)["/2"]

    def addition_type(**view):
        site = call("expressions", id=node, expression_id=addition, depth=0, **view)
        return site["items"][0]["type"]

    assert addition_type() == "i64"
    call("branch", name="source")
    tx = call("begin", branch="source")["tx"]
    call("mutate", tx=tx, id=b, payload=scalar("f64"))
    replace(call, tx, node, "/2/1/1", ["arg", 2])
    assert addition_type(tx=tx) == "i64"
    call("commit", tx=tx)

    tx = call("begin")["tx"]
    call("mutate", tx=tx, id=point, payload=layout(b))
    replace(call, tx, node, "/2", ["add", field(1), field(0)])
    assert addition_type(tx=tx) == "i64"
    before = call("diff", tx=tx)
    result = call("merge", tx=tx, source="source", error=True)
    assert result["count"] == 1 and result["conflicts"] == [node]
    assert result["conflict_details"] == [
        {"id": node, "expression_id": addition, "path": "/2", "reason": "guarded_move"}
    ]
    assert call("diff", tx=tx) == before and addition_type(tx=tx) == "i64"
    assert call("execute", tx=tx, id=node, args=[{"v": i} for i in [3, 5, 7]])["result"] == 8

    # Applying the same edits explicitly produces a well-typed program.
    call("mutate", tx=tx, id=b, payload=scalar("f64"))
    replace(call, tx, node, "/2/2/1", ["arg", 2])
    assert addition_type(tx=tx) == "f64"
    assert call("verify", tx=tx)["ok"]
    call("abort", tx=tx)


def policies(call, trusted, base):
    # Each parent type checks. Together the function would now return a bool.
    call("branch", name="type")
    tx = call("begin", branch="type")["tx"]
    replace(call, tx, BIND, "/1", True)
    call("commit", tx=tx)
    tx = call("begin")["tx"]
    replace(call, tx, BIND, "/2", ["local", 0])
    failed = call("merge", tx=tx, source="type", error=True)
    assert failed["error"] == "type" and failed["node"] == BIND
    assert call("execute", tx=tx, id=BIND, args=[0])["result"] == 1
    call("abort", tx=tx)

    # Importing another editor's approved change still requires local authority.
    trusted("branch", name="weaken")
    tx = trusted("begin", branch="weaken")["tx"]
    replace(trusted, tx, GUARD, "/1/2", -1)
    trusted("commit", tx=tx)
    tx = call("begin")["tx"]
    replace(call, tx, GUARD, "/2/2", 3)
    denied = call("merge", tx=tx, source="weaken", error=True)
    assert denied["error"] == "protected" and denied["node"] == GUARD
    assert call("execute", tx=tx, id=GUARD, args=[0], error=True)["error"] == "assertion"
    assert call("execute", tx=tx, id=GUARD, args=[2])["result"] == 6
    call("abort", tx=tx)

    # Combining two nonzero operands breaks the parents' zero-output test.
    call("branch", name="product")
    tx = call("begin", branch="product")["tx"]
    replace(call, tx, ZERO, "/2", 7)
    call("commit", tx=tx)
    tx = call("begin")["tx"]
    replace(call, tx, ZERO, "/1", 3)
    assert call("verify", tx=tx)["ok"]
    assert call("merge", tx=tx, source="product")["staged"] == 1
    rejected = call("commit", tx=tx, error=True)
    assert not rejected["ok"] and rejected["stats"]["test_executions"] == 1
    assert call("history")["head"] == base
    assert call("execute", tx=tx, id=ZERO, args=[0])["result"] == 21
    call("abort", tx=tx)


def limits(call):
    # 2,047 literals plus 2,046 additions. A single inserted binary operator
    # still fits in the 4,096-site budget. Two independent insertions do not.
    def tree(depth, shorten=False):
        if depth == 0 or (shorten and depth == 1):
            return 1
        return ["add", tree(depth - 1), tree(depth - 1, shorten)]

    def path(index):
        return "".join("/" + str(int(bit) + 1) for bit in f"{index:011b}")

    tx = call("begin")["tx"]
    info = call("create", tx=tx, id=ROOT, kind="function", payload=function(tree(11, True)))
    call("commit", tx=tx)

    def stage(branch, side, value, count=256):
        tx = call("begin", branch=branch)["tx"]
        edits = [{"path": path(2 * index + side), "body": value} for index in range(count)]
        call("mutate", tx=tx, id=ROOT, edits=edits, if_revision=info["revision"])
        return tx

    call("branch", name="wide")
    call("commit", tx=stage("wide", 0, 2))
    tx = stage("main", 1, 3)
    assert call("merge", tx=tx, source="wide")["staged"] == 1
    assert call("diff", tx=tx, id=ROOT)["total"] == 512
    assert call("execute", tx=tx, id=ROOT, args=[0])["result"] == 2815
    call("abort", tx=tx)

    tx = stage("main", 0, 4)
    before = call("diff", tx=tx)
    result = call("merge", tx=tx, source="wide", error=True)
    assert result["count"] == 1 and result["conflicts"] == [ROOT]
    assert [r["path"] for r in result["conflict_details"]] == [path(2 * i) for i in range(100)]
    assert call("diff", tx=tx) == before
    call("abort", tx=tx)

    call("branch", name="grow")
    extra = ["add", 1, 2]
    call("commit", tx=stage("grow", 0, extra, 1))
    tx = stage("main", 1, extra, 1)
    before = call("diff", tx=tx)
    assert call("merge", tx=tx, source="grow", error=True)["error"] == "limit"
    assert call("diff", tx=tx) == before
    call("abort", tx=tx)


def reviewed_merge(server, db):
    with Client(server, db) as reviewer:
        call = reviewer.call
        base = seed(call)
        call("branch", name="candidate", snapshot=base)

        def edit(branch, subject, body):
            tx = call("begin", branch=branch)["tx"]
            call("mutate", tx=tx, id=subject, body=body)
            return call("commit", tx=tx)["committed"]

        source = edit("candidate", RIGHT, ["mul", ARG, 8])
        target = edit("main", LEFT, ["mul", ARG, 5])
        assert call("work", ids=[LEFT, CALL, RIGHT], snapshot=target)["groups"] == [
            [LEFT, CALL], [RIGHT]]

        def pins(begin, source_commit):
            return dict(tx=begin["tx"], source="candidate", if_source=source_commit,
                        if_base=begin["base"], if_target=begin["snapshot"])

        tools = "graph.begin,graph.merge_preview,graph.abort,graph.diff"
        with Client(server, db, "--tools", tools) as author:
            params = pins(author.call("begin"), source)
            before = author.call("diff", tx=params["tx"])
            review = author.call("merge_preview", **params)
            assert review["staged"] == 0 and review["ok"]
            assert author.call("diff", tx=params["tx"]) == before
            assert "graph.merge_reviewed" not in {
                tool["name"] for tool in author.rpc("tools/list", {})["tools"]}
            try:
                author.call("merge_reviewed", if_review=review["review"], **params)
            except AssertionError as rejected:
                assert rejected.args[0]["error"]["message"] == "Unknown tool: graph.merge_reviewed"
            else:
                raise AssertionError("author session unexpectedly accepted integration")
            author.call("abort", tx=params["tx"])

        params = pins(call("begin"), source)
        staged = call("merge_reviewed", if_review=review["review"], **params)
        assert staged["verification"]["ok"] and staged["staged"] == 1
        source = edit("candidate", RIGHT, ["mul", ARG, 9])
        stale = call("commit", tx=params["tx"], error=True)
        assert stale["error"] == "conflict" and call("history")["head"] == target
        call("abort", tx=params["tx"])
        params = pins(call("begin"), source)
        assert call("merge_reviewed", if_review=review["review"], error=True, **params)["error"] == "conflict"
        review = call("merge_preview", **params)
        call("merge_reviewed", if_review=review["review"], **params)
        assert call("commit", tx=params["tx"])["snapshot"] == review["candidate"]
        assert call("execute", id=LEFT, args=[3])["result"] == 15
        assert call("execute", id=RIGHT, args=[3])["result"] == 27

        call("branch", name="cross-edges")
        source = edit("cross-edges", LEFT, ["mul", ARG, 6])
        target = call("begin")
        call("mutate", tx=target["tx"], id=CALL, body=["call", LEFT, ARG])
        draft = call("diff", tx=target["tx"])
        blocked = call("merge_preview", error=True, tx=target["tx"], source="cross-edges",
                       if_source=source, if_base=target["base"], if_target=draft["snapshot"])
        assert blocked["conflict_details"] == [dict(id=LEFT, against=CALL,
                                                   reason="changed_dependency", dependency=LEFT)]
        assert call("diff", tx=target["tx"]) == draft


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    server = parser.parse_args().bin / "graph-mcp"
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "merge.sqlite"
        with Client(server, db) as agent:
            base = seed(agent.call)
            ids = combine(agent.call, base)
        with Client(server, db) as agent, Client(server, db, "--no-cache") as fresh:
            compare(agent.call, fresh.call, ids)
            compatible(agent.call, fresh.call)
            wrappers(agent.call, base)
            restored_body(agent.call)
        with Client(server, db) as agent:
            conflicts(agent.call)
            with Client(server, db, "--allow-spec-changes") as trusted:
                policies(agent.call, trusted.call, base)
        with Client(server, Path(work) / "limits.sqlite") as agent:
            limits(agent.call)
        with Client(server, Path(work) / "guarded.sqlite", "--allow-spec-changes") as agent:
            guarded_move(agent.call)
        reviewed_merge(server, Path(work) / "reviewed.sqlite")


if __name__ == "__main__":
    main()
