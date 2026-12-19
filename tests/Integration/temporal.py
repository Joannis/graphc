"""Check temporal safety and fair progress, then replay an infinite trace prefix."""
import argparse
from pathlib import Path
import tempfile

from flow import create, trace
from live import pins, result, step
from service import Client
from specializations import a, b, stage


def main(tools, root):
    db = root / "temporal.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    act = ["if", b, 7, 0]
    update = step(["call", "$helper", a], act)
    law = ["eq", ["field", ["result"], "action"], act]
    request = {"initial": False, "transition": law, "recurrently": a, "fair_events": [True]}
    bounded = ["and", ["ge", a, 0], ["le", a, 100]]
    clamp = ["if", ["lt", a, 0], b, ["if", ["gt", a, 100], 100, a]]
    opt = {"variant": {"idle": {}, "set": {"x": "bool"}}}
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="temporal")
        ids = stage(call, [
            create("helper", ["bool"], "bool", a, effects=[]),
            create("flag", ["bool", "bool"], result("bool"), update, effects=[]),
            create("guard", ["bool", "bool"], "bool", ["assert", ["not", ["and", a, b]], a], effects=[]),
            create("wide", ["i64", "i64"], "i64", clamp, effects=[]),
            create("overflow", ["bool", "i64"], "i64", ["add", b, 1], effects=[]),
            create("options", [opt, "bool"], "bool", ["is_case", a, "set"], effects=[]),
            create("echo", ["bool", "bool"], "bool", trace("X", a), effects=["output"]),
            create("fp", ["f32", "bool"], "bool", b, effects=[]),
        ])

        def check(name="flag", initial=False, **fields):
            return call("verify_temporal", id=ids[name], request={"initial": initial, **fields})

        proof = check(**request)
        assert proof["format"] == guide["format"] and proof["status"] == "proven", proof
        assert proof["complete"] and proof["all_events"] and proof["states"] == 2
        assert proof["transitions"] == 4 and proof["stats"]["jit_links"] == 0
        warm = check(**request)
        assert warm["artifact"] == proof["artifact"] and warm["stats"]["query_executions"] == 0
        assert call("explain", id=ids["flag"], query="verify_temporal", request=request)["cache_status"] == "current"
        changed = call("verify_temporal", id=ids["flag"], verbose=True,
                       request={"initial": False, "invariant": ["not", a]})
        assert changed["model"] == proof["model"] and changed["status"] == "disproven"
        assert changed["counterexample"]["events"] == [True]
        assert changed["stats"]["queries"]["reachable_states"]["reused"] == 1
        assert check(transition=["not", law])["reason"] == "transition"
        assert check(transition=law, eventually=a)["counterexample"]["events"] == [False]
        assert check(initial=True, eventually=a)["status"] == "proven"
        assert check(initial=True, recurrently=a)["reason"] == "recurrently"
        assert check(enabled=["not", b])["reason"] == "deadlock"
        impossible = check(enabled=["not", a], eventually=a, fair_events=[True])
        assert impossible["status"] == "inconsistent"
        obligation = {"when": a, "then": ["not", a]}
        assert check(response=obligation, fair_events=[False])["status"] == "proven"
        late = check(response=obligation)["counterexample"]
        assert late["trigger"] > 0 and late["events"][late["trigger"] - 1]
        assert all(late["events"][late["trigger"]:])
        # An infinite cycle has to visit both events. Run it twice in a live worker.
        recurrent = check(response={"when": a, "then": False}, fair_events=[False, True])
        assert recurrent["status"] == "disproven" and recurrent["reason"] == "response"
        witness = recurrent["counterexample"]
        start = witness["repeat_from"]
        prefix, cycle = witness["events"][:start], witness["events"][start:]
        assert set(cycle) == {True, False} and prefix[witness["trigger"] - 1]
        live = call("live_start", id=ids["flag"], state=witness["initial"])
        for event in prefix:
            live = call("live_step", event=event, **pins(live))
        anchor = live["state"]
        for _ in range(2):
            for event in cycle:
                previous = live["state"]
                live = call("live_step", event=event, **pins(live))
                assert live["action"] == (7 if previous else 0)
            assert live["state"] == anchor
        call("live_stop", **pins(live))
        assert check("options")["event_count"] == 3
        assert check("guard")["counterexample"]["events"] == [True, True]
        assert check("guard")["counterexample"]["guard"] == "assertion"
        assert check("guard", enabled=["not", ["and", a, b]])["status"] == "proven"
        subset = check("wide", 0, events=[1, 200, -1], invariant=bounded)
        assert subset["status"] == "proven" and not subset["all_events"] and subset["states"] == 3
        for fields in ({"max_states": 2}, {"max_transitions": 2}, {"depth": 3}):
            cut = check("overflow", 0, **fields)
            assert cut["status"] == "unknown" and not cut["complete"] and not cut["reusable"]
        long = check("overflow", 0, events=[True], invariant=["lt", a, 1030], max_states=1031)
        assert long["status"] == "disproven" and long["counterexample"]["next_offset"] == 1024
        end = check("overflow", 0, events=[True], invariant=["lt", a, 1030], max_states=1031,
                    trace_offset=1024)
        assert end["model"] == long["model"] and end["counterexample"]["events"] == [True] * 6
        inductive = check("wide", 0, method="induction", invariant=bounded)
        assert inductive["status"] == "proven" and inductive["all_events"]
        assert not inductive["deadlocks_checked"] and inductive["stats"]["solver_checks"] > 0
        assert check("wide", 101, method="induction", invariant=bounded)["reason"] == "initial"
        abstract = check("overflow", 0, method="induction", invariant=["ge", a, 0])
        assert abstract["status"] == "unknown" and abstract["checkpoint"]["abstract"]
        assert "counterexample" not in abstract
        real = check("overflow", 2**63 - 1, method="induction", invariant=["ge", a, 0])
        assert real["status"] == "disproven" and not real["counterexample"]["abstract"]
        for key in ("fp", "echo"):
            assert check(key)["status"] == "unsupported"
        for bad in ({"events": []}, {"events": [False, False]}, {"events": [0]},
                    {"fair_events": [False]}, {"method": "induction", "eventually": True},
                    {"transition": 4}, {"invariant": b}, {"depth": 0}):
            call("verify_temporal", id=ids["flag"], request={"initial": False, **bad}, error=True)
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["helper"], body=False)
        failed = call("verify_temporal", id=ids["flag"], tx=tx, request=request)
        assert failed["model"] != proof["model"] and failed["status"] == "disproven", failed
        call("abort", tx=tx)

    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("verify_temporal", id=ids["flag"], request=request)
        assert fresh["artifact"] == proof["artifact"] and not fresh["stats"]["query_reused"]
        assert fresh["stats"]["solver_checks"] == 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
