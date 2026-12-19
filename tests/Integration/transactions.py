"""Check actual transition bodies under conflicting writes and response loss."""
import argparse
import json
from pathlib import Path
import tempfile

from distributed import layout, record
from flow import create, trace
from service import Client
from specializations import a, b, stage


def main(tools, root):
    db, mcp = root / "transactions.sqlite", tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    out = ["result"]
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        guide = call("describe", topic="transactions")
        def step(name, body, result="i64"):
            return create(name, ["i64", "i64"], result, body, effects=[])
        add = ["add", a, b]
        either = ["bit_or", a, b]
        reply = layout(action="i64", state="i64")
        handler = record(action=["if", ["eq", b, either], 409, 303], state=either)
        ids = stage(call, [
            step("sum", add), step("once", either), step("spec", ["bit_or", b, a]),
            step("action", handler, reply), step("bad", record(action=a, state=add), reply),
            step("guard", ["assert", ["lt", a, 2], either]),
            create("io", ["i64", "i64"], "i64", trace("!", b), effects=["output"]),
        ])
        base = dict(initial=0, requests=[1, 2])
        def check(name="once", status="proven", **opts):
            r = call("verify_transactions", id=ids[name], request={**base, **opts}, verbose=True)
            assert r["status"] == status, r
            return r

        lost = check("sum", "disproven", isolation="blind", max_faults=0)
        example = lost["counterexample"]
        assert lost["reason"] == "nonserial_commit"
        assert example["expected"] == 3 and example["actual"] in (1, 2)
        assert [x["kind"] for x in example["trace"]] == ["begin","begin","commit","commit"]
        assert check("sum", "disproven", isolation="blind", max_faults=0,
                     trace_offset=1)["counterexample"]["trace"] == example["trace"][1:]
        check("sum", isolation="blind", max_faults=0, clients=[1,1])
        check("sum", max_faults=0)
        # One client can restore the initial value while a reader still
        # holds an earlier snapshot. Both writes advance the epoch.
        aba = check("sum", max_faults=0, requests=[1, -1, 3], clients=[0, 0, 1],
                    isolation="optimistic", attempts=3)
        assert aba["conflicts"] and not aba["exhausted_states"]
        retry = check("sum", "disproven", requests=[2])
        assert retry["reason"] == "duplicate_effect", retry
        events = retry["counterexample"]["trace"]
        assert any(x["kind"] == "lost_reply" for x in events)
        actual = 0
        for e in events:
            if e["kind"] == "commit":
                actual = call("execute", id=ids["sum"], args=[2, actual])["result"]
        assert actual == retry["counterexample"]["actual"] == 4
        # A retry cannot use even an explicit exception for conflict replies
        # to change the state twice.
        assert check("bad", "disproven", retry=True)["reason"] == "duplicate_effect"
        assert check("action", "disproven")["reason"] == "retry_reply"
        action = ["field", out, "action"]
        check("action", retry=["eq", action, 409], transition=["eq", action, 303])
        assert check("action", "disproven", transition=["eq", action, 409])["reason"] == "transition"
        assert check("guard", "disproven")["counterexample"]["guard"] == "assertion"
        check("io", "unsupported")
        assert check(status="disproven", invariant=["lt", a, 3])["reason"] == "invariant"
        assert check(status="disproven", invariant=False)["reason"] == "initial_invariant"
        assert not check(status="disproven", covers=False)["covered"]
        assert check(status="disproven", attempts=1)["reason"] == "attempts_exhausted"
        assert check(require_completion=False, attempts=1)["exhausted_states"]
        for limit in ("max_states", "max_transitions"):
            r = check(status="unknown", **{limit:1})
            assert not r["complete"] and not r["reusable"]
        for error, key in [({"clients":[0]}, "field"), ({"max_faults":9}, "limit"),
                           ({"isolation":"none"}, "field"), ({"requests":[]}, "limit"),
                           ({"specification":ids["action"]}, "type"), ({"requests":[True]}, "type")]:
            failure = call("verify_transactions", id=ids["once"], request={**base, **error}, error=True)
            assert failure["error"] == key, failure
        opts = dict(specification=ids["spec"], isolation="optimistic",
                    invariant=["le", a, 3], transition=["ge", out, b], covers=["eq", out, 3])
        proof = check(**opts)
        assert proof["covered"] and proof["complete"] and proof["format"] == guide["format"]
        assert not proof["exhausted_states"] and not proof["stats"]["jit_links"]
        for key in ("rollbacks", "lost_replies", "crashes", "retry_commits",
                    "commit_edges", "conflicts", "completed_states"):
            assert proof[key] > 0, (key, proof)
        assert proof["stats"]["queries"]["finite_step"]["reused"]
        warm = check(**opts)
        assert proof["artifact"] == warm["artifact"] and not warm["stats"]["query_executions"]
        assert call("explain", id=ids["once"], query="verify_transactions",
                    request={**base, **opts})["cache_status"] == "current"
    with Client(mcp, db, "--no-cache") as agent:
        call = agent.call
        fresh = check(**opts)
        assert fresh["artifact"] == proof["artifact"] and fresh["key"] == proof["key"]
        assert fresh["stats"]["query_executions"] and not fresh["stats"]["query_reused"]
    rule = {"op":"graph.verify_transactions","id":ids["once"],"request":{**base,**opts},
            "references":{"specification":proof["specification"]}}
    policy = root / "policy.json"
    policy.write_text(json.dumps({"format":"graphc.policy/2","require":[],"analyses":[rule]}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        assert call("verify")["ok"]
        for name, body, expected in [("once", b, "analysis_failed"),
                                     ("spec", either, "reference_mismatch")]:
            tx = call("begin")["tx"]
            call("mutate", tx=tx, id=ids[name], body=body)
            error = call("commit", tx=tx, error=True)
            assert error["diagnostics"][0]["error"] == expected, error
            call("abort", tx=tx)
        assert not check(**opts)["stats"]["query_executions"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
