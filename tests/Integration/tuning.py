"""Exercise a supervised optimization cycle, stable entry replay and checked rollback."""
import argparse
from copy import deepcopy
from pathlib import Path
import tempfile

from semantic_library import ARG, FLAGS, OUT, Client, claim, create, uid

SOURCE = uid("scale")
OTHER = uid("equivalent")
WRONG = uid("wrong")
B = ["arg", 1]
TERM = ["mul", ARG, B]


def inputs(n):
    return [[[1, n], [-4, n]], [[0, n], [8, n], [21, n]]]


def setup(call):
    tx = call("begin")["tx"]
    changes = [create(key, "function", dict(interface=dict(params=["i64", "i64"], result="i64"),
                                            effects=[], body=body))
               for key, body in (("scale", TERM), ("equivalent", ["mul", B, ARG]),
                                 ("wrong", ["mul", ARG, 3]))]
    changes.extend([claim("scale", True, ["eq", OUT, TERM]),
                    create("example", "test", dict(subject=SOURCE, args=[3, 9], expected=27))])
    call("batch", tx=tx, changes=changes)
    assert call("commit", tx=tx)["ok"]


def apply(call, decision):
    tx = call("begin")["tx"]
    call("batch", tx=tx, changes=decision["changes"])
    assert call("commit", tx=tx)["ok"]


def tuned(call, n, **kwargs):
    return call("tune", id=SOURCE, request=dict(windows=inputs(n), objective="hot_path",
                measure=dict(argument=1, repetitions=128, candidates=[OTHER, WRONG]), **kwargs))


def replay(call, profiles, **kwargs):
    return call("tune", id=SOURCE, request=dict(profiles=profiles, **kwargs))


def check(call, decision):
    assert decision["proof"]["status"] == "proven"
    assert decision["authority"] == "specification" and decision["authorized"]
    entry = decision["entry"]
    assert call("execute", id=entry, args=[9, 3])["result"] == 27
    assert call("execute", id=entry, args=[-3, 5])["result"] == -15
    proof = call("verify", id=entry)
    assert proof["ok"] and proof["obligations"] == 2
    compiled = call("compile", id=entry)
    assert compiled["resolutions"][0]["optimization"] == decision["artifact"]
    assert call("explain", id=decision["manifest"])["query"] == "check_optimization"
    return compiled["items"]


def run(binary, db):
    with Client(binary, db, *FLAGS) as agent:
        call = agent.call
        setup(call)
        spec = dict(objective="hot_path")
        initial = call("tune", id=SOURCE, request=dict(windows=inputs(3), **spec,
                       measure=dict(argument=1, repetitions=128)))
        for window in initial["profiles"]:
            assert window["measurements"][-1]["source"] == OTHER
        # WRONG agrees on every row here. Only the universal proof rejects it.
        discovered = call("profile", id=SOURCE, inputs=inputs(3)[0],
                          request=dict(discover=True, specialize=False, repetitions=8))
        assert discovered["excluded"][0]["source"] == WRONG
        assert discovered["excluded"][0]["verification"]["status"] == "disproven"
        for options in (dict(discover=False), dict(discover=True, candidates=[])):
            alone = call("profile", id=SOURCE, inputs=inputs(3)[0],
                         request=dict(**options, specialize=False, repetitions=8))
            assert not alone["excluded"] and len(alone["profile"]["measurements"]) == 1
        assert initial["status"] == "created" and initial["epoch"] == 1
        assert initial["timed_calls"] == 3 * 7 * 128 * 5 and initial["stats"]["jit_links"] >= 6
        assert initial["observation"] == "empirical" and len(initial["profiles"]) == 2
        for rejected in initial["excluded"]:
            assert rejected[0]["source"] == WRONG
            assert rejected[0]["verification"]["status"] == "disproven"
        warm = replay(call, initial["profiles"], **spec)
        for key in ("entry", "candidate", "changes", "proof", "revision", "artifact"):
            assert warm[key] == initial[key]
        assert not warm["timed_calls"] and not warm["stats"]["solver_checks"]
        assert not warm["stats"]["test_executions"] and not warm["stats"]["jit_links"]
        for bad in (dict(windows=[]), dict(profiles=initial["profiles"][:1]),
                    dict(profiles=initial["profiles"], measure={}), dict(rollback=True)):
            assert call("tune", id=SOURCE, request=bad, error=True)["error"] in ("field", "range")
        edited = deepcopy(initial["profiles"])
        edited[0]["measurements"][1]["proof"] = "0" * 64
        err = call("tune", id=SOURCE, request=dict(profiles=edited, **spec), error=True)
        assert err["error"] == "profile"
    with Client(binary, db, *FLAGS, "--no-cache") as cold:
        fresh = replay(cold.call, initial["profiles"], **spec)
        for key in ("changes", "proof", "revision", "artifact", "entry", "candidate"):
            assert fresh[key] == initial[key]
        assert fresh["stats"]["solver_checks"] and fresh["stats"]["test_executions"]
        assert not fresh["timed_calls"]
        apply(cold.call, initial)
        compiled = check(cold.call, initial)
    with Client(binary, db, *FLAGS) as agent:
        call = agent.call
        assert check(call, initial) == compiled
        entry = initial["entry"]
        current = dict(if_revision=initial["revision"])
        retained = replay(call, initial["profiles"], **spec, **current)
        assert retained["status"] == "unchanged" and not retained["changes"]
        assert retained["epoch"] == 1
        alt = tuned(call, 5, **current)
        assert alt["entry"] == entry and alt["epoch"] == 2 and alt["body_changed"]
        split = replay(call, [initial["profiles"][0], alt["profiles"][1]], **spec, **current)
        assert split["status"] == "hold" and not split["changes"] and split["entry"] == entry
        for settings in ({}, dict(if_revision="0" * 64)):
            bad = dict(profiles=initial["profiles"], **settings)
            assert call("tune", id=SOURCE, request=bad, error=True)["error"] == "conflict"
        apply(call, alt)
        assert check(call, alt) != compiled
        current = dict(if_revision=alt["revision"])
        # Deterministic latency observations for testing the threshold. Neither
        # their magnitude nor the raw samples count as proof of performance.
        calibrated = deepcopy(alt["profiles"])
        for profile in calibrated:
            for observation, ns in zip(profile["measurements"], (1000, 900, 600), strict=True):
                observation.update(samples_ns=[ns] * 7, median_ns=ns)
        fast = replay(call, calibrated, minimum_gain_percent=25, **current)
        assert fast["chosen"] == OTHER and fast["epoch"] == 3 and not fast["timed_calls"]
        strict = replay(call, calibrated, minimum_gain_percent=50, **current)
        assert strict["chosen"] == SOURCE and strict["proof"]["status"] == "proven"
        apply(call, fast)
        check(call, fast)
        tx = call("begin")["tx"]
        assert call("batch", tx=tx, changes=strict["changes"], error=True)["error"] == "conflict"
        call("abort", tx=tx)
        for target in (SOURCE, OTHER, entry):
            tx = call("begin")["tx"]
            call("mutate", id=target, tx=tx, body=["sub", ARG, B])
            err = call("compile", id=entry, tx=tx, error=True)
            assert err["error"] == "stale_profile" and err["node"] == target
            call("abort", tx=tx)
        # Re-measuring the same choice updates only the decision, not its object.
        current = dict(if_revision=fast["revision"])
        refreshed = replay(call, calibrated, minimum_gain_percent=20, **current)
        assert refreshed["status"] == "refreshed" and not refreshed["body_changed"]
        assert len(refreshed["changes"]) == 1
        apply(call, refreshed)
        check(call, refreshed)
        current = dict(if_revision=refreshed["revision"])
        rollback = call("tune", id=SOURCE, request=dict(rollback=True, **current))
        assert rollback["entry"] == entry and rollback["status"] == "rolled_back"
        assert not rollback["profiles"] and rollback["epoch"] == 5
        apply(call, rollback)
        check(call, rollback)
        tx = call("begin")["tx"]
        call("mutate", id=OTHER, tx=tx, body=["sub", ARG, B])
        assert call("compile", id=entry, tx=tx)["items"]
        call("abort", tx=tx)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve() / "graph-mcp", Path(work) / "tuning.sqlite")
