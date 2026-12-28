"""A sampled edit cannot bypass a proof, a caller, a test or a protected guard."""
import argparse
import tempfile
from pathlib import Path

from semantic_library import ARG, FLAGS, OUT, Client, claim, function, uid, unit

ROOT = uid("sign")
CORRECT = ["if", ["ge", ARG, 0], 5, 7]
BUG = ["if", ["lt", ARG, 0], 5, 7]


def fixture(call, wrong=BUG, expected=5, extra=()):
    tx = call("begin")["tx"]
    changes = [function("sign", wrong), claim("sign", True, ["eq", OUT, CORRECT]),
               unit("sign", 1, expected), *extra]
    call("batch", tx=tx, changes=changes)
    return tx


def search(call, tx, **request):
    return call("repair", id=ROOT, tx=tx, request=request)


def positive(call, tx):
    before = call("verify", tx=tx, id=ROOT, error=True)
    assert not before["ok"]
    first = search(call, tx, path="/1")
    assert first["status"] == "verified" and first["authority"] == "implementation", first
    assert {x["status"] for x in first["evidence"]} == {"passed", "proven"}
    assert [w["args"] for w in first["witnesses"]] == [[0], [1]]
    assert first["search"]["refuted_by_witness"] and first["search"]["policy_checks"] == 1
    edit, = first["changes"]
    assert edit["op"] == "graph.mutate" and edit["args"]["id"] == ROOT
    assert edit["args"]["edits"] == [{"path": "/1", "body": CORRECT[1]}]
    assert not call("verify", tx=tx, id=ROOT, error=True)["ok"]
    return first


def negative(call):
    tx = fixture(call)
    short = search(call, tx, path="/1", attempts=1)
    assert short["status"] == "unresolved" and short["search"]["limit_reached"]
    assert not short["changes"] and len(short["witnesses"]) == 2
    for request in (dict(attempts=0), dict(edits=3), dict(candidates=513), dict(path="/8"),
                    dict(weaken=True), dict(expression_id=ROOT, path="")):
        error = call("repair", id=ROOT, request=request, tx=tx, error=True)
        assert error["error"] in ("field", "path", "range"), error
    call("abort", tx=tx)
    tx = fixture(call, ["if", CORRECT[1], 2, 10])
    assert not search(call, tx)["changes"]
    double = search(call, tx, edits=2, candidates=256)
    assert len(double["changes"][0]["args"]["edits"]) == 2
    assert double["search"]["refuted_by_witness"] > 50
    call("abort", tx=tx)
    tx = fixture(call, expected=7)
    bad = search(call, tx)
    assert not bad["changes"] and bad["policy_rejection"]["obligation"] == uid("sign/test")
    call("abort", tx=tx)
    tx = fixture(call, extra=[function("caller", ["call", ROOT, ARG]), unit("caller", 0, 7)])
    caller = search(call, tx)
    assert not caller["changes"] and caller["policy_rejection"]["obligation"] == uid("caller/test")
    call("abort", tx=tx)
    tx = fixture(call, ["assert", ["lt", ARG, 0], CORRECT])
    guard = search(call, tx, path="/1")
    assert guard["status"] == "unresolved" and not guard["changes"]
    assert guard["search"]["policy_checks"] == 0
    call("abort", tx=tx)
    tx = call("begin")["tx"]
    call("batch", tx=tx, changes=[function("sign", ARG)])
    assert search(call, tx)["status"] == "missing_contract"
    call("abort", tx=tx)
    tx = fixture(call)
    call("batch", tx=tx, changes=[function("indirect", ["call", ROOT, ARG])])
    assert call("repair", tx=tx, id=uid("indirect"), error=True)["error"] == "unsupported"
    call("abort", tx=tx)


def repeated_literals(call):
    tx = call("begin")["tx"]
    # Repeated zeros in the postcondition collide with the first neighboring
    # literal. A tight budget must count each offered value only once.
    desired = ["add", ["sub", 0, 0], 6]
    call("batch", tx=tx, changes=[
        function("sign", 1), claim("sign", True, ["eq", OUT, desired]), unit("sign", 1, 6),
    ])
    short = search(call, tx, candidates=2)
    assert short["status"] == "unresolved" and not short["changes"], short
    assert short["search"]["inspected"] == 2 and short["search"]["limit_reached"], short
    exact = search(call, tx, candidates=3)
    assert exact["status"] == "verified", exact
    assert exact["search"]["inspected"] == 3 and exact["search"]["refuted_by_witness"] == 2, exact
    change, = exact["changes"]
    assert change["args"]["edits"] == [{"path": "", "body": 6}], exact
    call("abort", tx=tx)

    # At either I64 boundary, the in-range neighboring literal comes first.
    for original, expected in ((-(1 << 63), -(1 << 63) + 1), ((1 << 63) - 1, (1 << 63) - 2)):
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[
            function("sign", original), claim("sign", True, ["eq", OUT, expected]), unit("sign", 1, expected),
        ])
        result = search(call, tx, candidates=1)
        assert result["status"] == "verified" and result["search"]["inspected"] == 1, result
        change, = result["changes"]
        assert change["args"]["edits"] == [{"path": "", "body": expected}], result
        call("abort", tx=tx)


def workflow(binary, db):
    def prepare(call, **request):
        tx = fixture(call)
        revision = call("diff", tx=tx)["snapshot"]
        pin = {"tx": tx, "revision": revision, "intent": "repair"}
        focus = call("expressions", tx=tx, id=ROOT, path="/1", depth=0)["items"][0]
        preview = call("workflow", **pin, id=ROOT, request={
            "expression_id": focus["expression_id"], **request})
        return pin, focus["expression_id"], preview

    with Client(binary, db, *FLAGS, "--policy", "critical") as agent:
        call = agent.call
        pin, site, compact = prepare(call)
        tx = pin["tx"]
        assert compact["status"] == "preview" and compact["work"]["solver_checks"]
        assert compact["work"]["test_executions"] > 0
        assert "details" not in compact and "changes" not in compact
        review = compact["review"]
        assert call("diff", tx=tx)["snapshot"] == pin["revision"]
        details = call("workflow", **pin, request={"review": review})["details"]
        assert details["preview"]["snapshot"] == compact["candidate"]
        assert details["changes"][0]["args"]["edits"] == [{"path": "/1", "body": CORRECT[1]}]
        ordinary = call("preview", tx=tx, changes=details["changes"])
        assert ordinary["review"] == review
        warm = call("workflow", **pin, id=ROOT, request={"expression_id": site})
        assert warm["review"] == review and warm["work"]["test_executions"] == 0
        assert warm["work"]["query_reused"] > 0

        unresolved = call("workflow", **pin, id=ROOT, request={"expression_id": site, "attempts": 1})
        assert unresolved["status"] == "unresolved" and unresolved["limit_reached"]
        assert unresolved["witness"]["args"] == [0] and unresolved["expression_id"] == site
        assert unresolved["focus"]["body"] == BUG[1] and unresolved["focus"]["type"] == "bool"
        assert "review" not in unresolved
        wrong = call("workflow", **pin, id=ROOT, request={"expression_id": site, "body": ["gt", ARG, 0]})
        assert wrong["status"] == "failed" and "review" not in wrong
        assert "diagnostic" in wrong and call("diff", tx=tx)["snapshot"] == pin["revision"]
        assert call("workflow", **pin, request={"review": review})["status"] == "details"

        other = fixture(call)
        assert call("workflow", **dict(pin, tx=other), request={"review": review},
                    error=True)["error"] == "review"
        call("abort", tx=other)
        fixed = call("workflow", **pin, id=ROOT, request={"expression_id": site, "body": CORRECT[1]})
        assert fixed["status"] == "preview" and fixed["candidate"] == compact["candidate"]
        assert fixed["review"] != review
        assert call("stage_review", tx=tx, review=review, error=True)["error"] == "review"
        staged = call("stage_review", tx=tx, review=fixed["review"])
        assert staged["staged"] and staged["snapshot"] == fixed["candidate"]
        assert call("workflow", **pin, id=ROOT, error=True)["error"] == "conflict"
        assert call("commit", tx=tx)["ok"]
        assert call("execute", id=ROOT, args=[0])["result"] == 5

        guard = call("begin")["tx"]
        guarded = call("mutate", tx=guard, id=ROOT, body=["assert", ["lt", ARG, 0], CORRECT])
        focus = call("expressions", tx=guard, id=ROOT, path="/1", depth=0)["items"][0]
        denied = call("workflow", intent="repair", tx=guard, id=ROOT, error=True,
                      revision=call("diff", tx=guard)["snapshot"],
                      request={"expression_id": focus["expression_id"], "body": True})
        assert denied["error"] == "protected"
        assert call("query", tx=guard, id=ROOT)["revision"] == guarded["revision"]
        call("abort", tx=guard)

    with Client(binary, db.parent / "fresh.sqlite", *FLAGS, "--policy", "critical", "--no-cache") as agent:
        pin, _, fresh = prepare(agent.call)
        assert fresh["candidate"] == compact["candidate"] and fresh["review"] == review
        assert fresh["work"]["solver_checks"] and fresh["work"]["test_executions"]
        assert fresh["work"]["query_reused"] == 0
        assert agent.call("stage_review", tx=pin["tx"], review=review)["staged"]
        assert agent.call("commit", tx=pin["tx"])["ok"]

    tools = ",".join("graph." + op for op in (
        "begin", "create", "add_test", "batch", "diff", "expressions", "preview", "repair", "workflow"))
    with Client(binary, db.parent / "restricted.sqlite", *FLAGS, "--tools", tools) as agent:
        tx = fixture(agent.call)
        revision = agent.call("diff", tx=tx)["snapshot"]
        denied = agent.call("workflow", intent="repair", tx=tx, revision=revision, id=ROOT, error=True)
        assert denied["error"] == "operation"
        focus = agent.call("expressions", tx=tx, id=ROOT, path="/1", depth=0)["items"][0]
        denied = agent.call("workflow", intent="repair", tx=tx, revision=revision, id=ROOT,
                            request={"expression_id": focus["expression_id"], "body": CORRECT[1]},
                            error=True)
        assert denied["error"] == "operation"
        assert agent.call("diff", tx=tx)["snapshot"] == revision


def run(binary, db):
    with Client(binary, db, *FLAGS) as agent:
        call = agent.call
        description = call("describe", topic="construction")
        assert description["repair"]["edits"] == 1
        workflow = description["workflow"]
        assert "graph.preview" in workflow and "graph.stage_review" in workflow
        assert "graph.commit" in workflow and "Preview changes with graph.batch" not in workflow
        tx = fixture(call)
        first = positive(call, tx)
        focus = call("expressions", id=ROOT, tx=tx)["items"][1]["expression_id"]
        warm = search(call, tx, expression_id=focus)
        for key in ("changes", "candidate", "search", "witnesses", "evidence"):
            assert warm[key] == first[key], key
        for counter in ("solver_checks", "test_executions", "compilation_executions"):
            assert warm["stats"][counter] == 0
        call("mutate", id=ROOT, tx=tx, body=ARG)
        assert call("batch", tx=tx, changes=first["changes"], error=True)["error"] == "conflict"
        call("abort", tx=tx)
        negative(call)
        repeated_literals(call)
    with Client(binary, db, *FLAGS, "--no-cache") as cold:
        tx = fixture(cold.call)
        fresh = positive(cold.call, tx)
        for key in ("changes", "candidate", "search", "witnesses", "evidence"):
            assert fresh[key] == first[key], key
        assert fresh["stats"]["test_executions"] and fresh["stats"]["solver_checks"]
        rev_before = cold.call("query", tx=tx, id=ROOT)["revision"]
        plan = cold.call("preview", tx=tx, changes=first["changes"])
        assert not plan["staged"]
        assert cold.call("query", tx=tx, id=ROOT)["revision"] == rev_before
        assert cold.call("verify", tx=tx, id=ROOT, error=True)["ok"] is not True
        staged = cold.call("stage_review", tx=tx, review=plan["review"])
        assert staged["staged"]
        assert search(cold.call, tx)["status"] == "already_proven"
        assert cold.call("commit", tx=tx)["ok"]
        assert cold.call("execute", id=ROOT, args=[0])["result"] == 5
    with Client(binary, db, "--structured-only") as agent:
        # A normal implementation-only session can use the same flow.
        call = agent.call
        tx = call("begin")["tx"]
        call("mutate", id=ROOT, tx=tx, body=BUG)
        fixed = search(call, tx, path="/1")
        assert fixed["status"] == "verified"
        call("batch", tx=tx, changes=fixed["changes"])
        assert call("commit", tx=tx)["ok"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        binary = parser.parse_args().bin.resolve() / "graph-mcp"
        run(binary, Path(work) / "repair.sqlite")
        workflow(binary, Path(work) / "workflow.sqlite")
