"""Exercise distinct programs under reorder, duplication, timeout and reply loss."""
import argparse
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client
from specializations import a, b, stage


def record(**fields):
    return ["record", fields]


def layout(**fields):
    return {"record": fields}


def main(tools, root):
    db = root / "distributed.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    state = layout(seen="i64", total="i64")
    message = layout(id="i64", delta="i64")
    identifier, delta = ["field", a, "id"], ["field", a, "delta"]
    seen, old = ["field", b, "seen"], ["field", b, "total"]
    fresh = ["eq", ["bit_and", seen, identifier], 0]
    def apply(value):
        return record(seen=["bit_or", seen, identifier], total=value)

    total = ["add", old, delta]
    increment = apply(["if", fresh, total, old])
    replace = apply(["if", fresh, delta, old])
    partial = layout(accepted="bool", state=state)
    answering = layout(accepted="bool", state=state, reply="i64")
    response = layout(reply="i64", state="i64")
    plus = ["add", b, delta]
    empty = {"seen": 0, "total": 0}
    one, two = {"id": 1, "delta": 3}, {"id": 2, "delta": 7}

    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="distributed")
        def handle(name, body, result=state):
            return create(name, [message, state], result, body, effects=[])

        ids = stage(call, [
            create("total", [state], "i64", ["field", a, "total"], effects=[]),
            create("add", [message, "i64"], "i64", plus, effects=[]),
            create("assign", [message, "i64"], "i64", delta, effects=[]),
            create("receipt", [message, "i64"], response, record(reply=delta, state=plus), effects=[]),
            create("balance", [message, "i64"], response, record(reply=plus, state=plus), effects=[]),
            handle("sum", increment), handle("replace", replace), handle("twice", apply(total)),
            handle("guard", ["assert", fresh, increment]),
            handle("once", record(accepted=fresh, state=increment), partial),
            handle("no", record(accepted=False, state=b), partial),
            handle("effect", record(accepted=False, state=increment), partial),
            handle("stable", record(accepted=True, state=increment, reply=delta), answering),
            handle("unstable", record(accepted=True, state=increment, reply=["if", fresh, delta, 0]), answering),
            handle("latest", record(accepted=True, state=increment, reply=total), answering),
            create("bare", ["i64", "i64"], "i64", ["bit_or", a, b], effects=[]),
            create("output", [message, state], state, trace("!", b), effects=["output"]),
        ])
        base = {"initial": empty, "observe": ids["total"], "messages": [one, two],
                "specification": ids["add"], "window": 1, "max_losses": 1}

        def check(name="sum", req=base, **options):
            return call("verify_distributed", id=ids[name], request={**req, **options}, verbose=True)

        proof = check()
        assert proof["format"] == guide["format"] and proof["status"] == "proven", proof
        assert proof["complete"] and proof["completed_states"] and not proof["exhausted_states"]
        for key in ("late_deliveries", "duplicate_deliveries", "retry_edges", "reply_losses", "request_losses"):
            assert proof[key] > 0, (key, proof)
        assert not proof["stats"]["jit_links"]
        warm = check()
        assert proof["artifact"] == warm["artifact"] and not warm["stats"]["query_executions"]
        assert call("explain", id=ids["sum"], query="verify_distributed", request=base)["cache_status"] == "current"
        weak = check(window=2)
        assert weak["reason"] == "out_of_order"
        assert weak["counterexample"]["trace"][-1]["message"] == 1
        assert weak["stats"]["queries"]["finite_step"]["reused"]
        parallel = {"window": 2, "consistency": "convergent", "peers": [empty],
                    "attempts": 1, "max_losses": 0}
        replicas = check(**parallel)
        assert replicas["status"] == "proven" and replicas["compared_subsets"] == 4, replicas
        assert replicas["replicas"] == 2
        divergence = check("replace", specification=ids["assign"], **parallel)
        assert divergence["reason"] == "divergent_observation"
        witness = divergence["counterexample"]
        assert witness["applied_mask"] == 3 and {witness["observed"], witness["expected"]} == {3, 7}
        assert witness["trace"] != witness["other_trace"] or witness["replica"] != witness["other_replica"]
        # The same two schedules are valid when no agreement is required.
        assert check("replace", specification=ids["assign"], **{**parallel, "consistency": "unordered"})["status"] == "proven"
        assert check("replace", specification=ids["assign"], **{**parallel, "peers": []})["reason"] == "divergent_observation"
        assert check("latest", specification=ids["balance"], **parallel)["reason"] == "replica_reply"
        # Capture both accepted deliveries and replay in the actual worker.
        duplicate = check("twice", attempts=1, copies=2, max_losses=0)
        assert duplicate["reason"] == "duplicate_effect", duplicate
        trace_events = duplicate["counterexample"]["trace"]
        current = empty
        for step in trace_events:
            if step["op"] == "deliver":
                msg = base["messages"][step["message"]]
                current = call("execute", id=ids["twice"], args=[msg, current])["result"]
        assert current["total"] == duplicate["counterexample"]["observed"] == 6
        page = check("twice", attempts=1, copies=2, max_losses=0, trace_offset=1)
        assert page["counterexample"]["trace"] == trace_events[1:]
        # Two distinct operations cannot be merged merely because their bytes match.
        assert check(messages=[one, one])["reason"] == "incorrect_effect"
        assert check("guard")["counterexample"]["guard"] == "assertion"
        assert check("effect")["reason"] == "rejected_effect"
        assert check("no", require_delivery=False)["status"] == "inconsistent"
        assert check("output")["status"] == "unsupported"
        assert check("stable", specification=ids["receipt"])["status"] == "proven"
        assert check("unstable", specification=ids["receipt"])["reason"] == "unstable_reply"
        assert check("stable", specification=ids["balance"])["reason"] == "incorrect_reply"
        missed = check("once", loss="reply", messages=[one])
        assert missed["reason"] == "delivery_exhausted"
        assert "lose_reply" in [s["op"] for s in missed["counterexample"]["trace"]]
        safety = check("once", loss="reply", messages=[one], require_delivery=False)
        assert safety["status"] == "proven" and safety["exhausted_states"] and safety["completed_states"]
        # A one-message idempotent receiver tolerates exactly attempts-1 losses,
        # regardless of whether a request, reply or a mix can be lost.
        bare = {"initial": 0, "messages": [4], "specification": ids["bare"]}
        for attempts in range(1, 4):
            for losses in range(4):
                for kind in ("request", "reply", "both"):
                    result = check("bare", bare, attempts=attempts, max_losses=losses, loss=kind)
                    assert (result["status"] == "proven") == (losses < attempts), result
                    if losses >= attempts:
                        assert result["reason"] == "delivery_exhausted"
        for opt in ("max_states", "max_transitions"):
            cut = check(**{opt: 1})
            assert cut["status"] == "unknown" and cut["reason"] == opt
            assert not cut["complete"] and not cut["reusable"]
        for invalid in ({"attempts": 0}, {"messages": []}, {"messages": [one]*9}, {"copies": 5},
                        {"peers": [{**empty, "total": 1}]}, {"loss": "other"}, {"window": 0},
                        {"max_losses": 9}, {"consistency": "weak"}, {"observe": ids["sum"]},
                        {"specification": ids["stable"]}, {"unknown": 2}):
            call("verify_distributed", id=ids["sum"], request={**base, **invalid}, error=True)
        tx = call("begin")["tx"]
        call("mutate", id=ids["sum"], tx=tx, body=apply(total))
        edited = call("verify_distributed", id=ids["sum"], tx=tx, request=base)
        assert edited["status"] == "disproven" and edited["handler"] != proof["handler"]
        assert edited["specification"] == proof["specification"]
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("verify_distributed", id=ids["sum"], request=base)
        assert fresh["artifact"] == proof["artifact"] and not fresh["stats"]["query_reused"]
        failed = client.call("verify_distributed", id=ids["replace"],
                             request={**base, **parallel, "specification": ids["assign"]})
        assert failed["artifact"] == divergence["artifact"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
