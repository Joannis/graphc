"""Measure in a native worker, then replay an equivalence-checked resolution."""
import argparse
from copy import deepcopy
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client, run
from specializations import a, b, stage


def analyses(call, ids, entry):
    # A model's reference, observer and recovery can depend on a selection
    # without sharing the tested function's implementation closure.
    disk = {"array": "i64", "length": 1}
    op = call("describe", topic="crash_consistency")["action"]
    plan = {"array": op, "length": 1}
    nop = ["array", ["variant", op, "nop", {}]]
    unchanged = ["call", entry, ["at", a, 0], 1]
    controls = stage(call, [
        create("see", [disk], "i64", unchanged, effects=[]),
        create("plain", [disk], "i64", ["at", a, 0], effects=[]),
        create("store", ["i64", disk], plan, nop, effects=[]),
        create("recover", [disk], plan, ["let", unchanged, nop], effects=[]),
    ])
    once = {"initial": 2, "messages": [1], "specification": ids["fast"]}
    durable = {"initial": [2], "requests": [1], "specification": ids["fast"],
               "observe": controls["plain"]}
    return [
        ("information_flow", entry, {}, "source"),
        ("discover_invariants", entry,
         {"ensures": ["eq", ["result"], ["mul", a, b]], "limit": 1}, "source"),
        ("verify_temporal", entry, {"initial": 2, "events": [1], "invariant": ["eq", a, 2]}, "source"),
        ("verify_transactions", entry, {"initial":2, "requests":[1]}, "source"),
        ("verify_transactions", ids["fast"], {"initial":2, "requests":[1], "specification":entry}, "specification"),
        ("verify_distributed", entry, once, "source"),
        ("verify_distributed", ids["fast"], dict(once, specification=entry), "specification"),
        ("verify_crash_consistency", controls["store"], dict(durable, specification=entry), "specification"),
        ("verify_crash_consistency", controls["store"], dict(durable, observe=controls["see"]), "observe"),
        ("verify_crash_consistency", controls["store"], dict(durable, recover=controls["recover"]), "recover"),
    ]


def check_pins(call, methods, **kwargs):
    results = []
    for op, subject, req, role in methods:
        answer = call(op, id=subject, request=req, **kwargs)
        if kwargs.get("error"):
            assert answer["error"] in ("stale_profile", "profile"), (op, role, answer)
        else:
            assert answer["status"] in ("compatible", "proven"), (op, role, answer)
            assert answer["resolutions"][role][0]["optimization"]
            results.append((answer.get("artifact"), answer["resolutions"]))
    return results


def main(tools, root):
    db = root / "pgo.sqlite"
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    flags = ["--allow-spec-changes", "--timeout-ms", "12000"]
    product = ["mul", a, b]
    work = ["fold", 64, 64, product, ["add", ["local", 0], 0]]
    with Client(mcp, db, *flags) as client:
        call = client.call
        sample = call("describe", topic="pgo")
        data = [create(k, ["i64", "i64"], "i64", body, effects=[]) for k, body in [
            ("original", work), ("fast", product), ("wrong", ["mul", a, 3]),
            ("division", ["div", a, b]), ("other", ["sub", a, b])]]
        data += [create("effect", ["i64", "i64"], "i64", trace("X", product), effects=["output"]),
                 create("branch", ["bool", "i64"], "i64", ["if", a, b, ["sub", 0, b]], effects=[]),
                 create("tiny", ["i32", "i32"], "i32", product, effects=[])]
        ids = stage(call, data)
        source = ids["original"]
        options = dict(argument=1, candidates=[ids[x] for x in ("fast", "wrong", "effect")],
                       repetitions=2048)
        inputs = [[i - 7, 3] for i in range(16)]

        def profile(**kwargs):
            return call("profile", id=source, inputs=inputs, request=options, **kwargs)

        observed = profile()
        report = observed["profile"]
        assert report["format"] == sample["format"]
        assert observed["samples"] == 21 and observed["stats"]["jit_links"] == 3
        assert observed["timed_calls"] == 21 * len(inputs) * options["repetitions"]
        baseline, specialized, equivalent = report["measurements"]
        assert specialized["hot"] == {"argument": 1, "value": 3, "count": len(inputs)}
        assert equivalent["source"] == ids["fast"] and equivalent["hot"] is None
        for obs in report["measurements"]:
            assert len(obs["samples_ns"]) == 7
            assert obs["median_ns"] == sorted(obs["samples_ns"])[3] > 0
            assert obs["result"] == baseline["result"]
        # The bad alternative agrees on every training row. It never reaches a timed worker.
        wrong, effect = observed["excluded"]
        assert wrong["source"] == ids["wrong"] and wrong["verification"]["status"] == "disproven"
        witness = wrong["verification"]["details"]["counterexample"]
        # All rows with first argument zero agree. The first unsigned
        # tuple that distinguishes the two products is (1, 0).
        assert witness["canonical"] and witness["args"] == [1, 0], witness
        assert witness["args"] not in inputs and witness["left"] != witness["right"]
        assert effect["source"] == ids["effect"] and effect["reason"] == "profile"
        again = profile()
        assert again["stats"]["jit_links"] == 3 and again["stats"]["compilation_executions"] == 0
        assert again["excluded"] == observed["excluded"]
        assert again["stats"]["solver_checks"] == 0 and again["samples"] == 21, again["stats"]
        assert again["profile"]["workload"] == report["workload"]
        req = dict(profile=report, digest=observed["digest"])
        result = call("optimize", id=source, request=req)
        fastest = min(report["measurements"], key=lambda x: x["median_ns"])
        expected = fastest if fastest["median_ns"] * 100 <= baseline["median_ns"] * 95 else baseline
        assert result["entry"] == expected["id"] and result["stats"]["jit_links"] == 0
        print("median batch nanoseconds", [obs["median_ns"] for obs in report["measurements"]])
        unchanged = call("optimize", id=source, request=dict(req, minimum_gain_percent=100))
        assert not unchanged["changes"] and unchanged["entry"] == source
        # Independently test deterministic selection with a fixed, untrusted observation.
        predicted = deepcopy(report)
        for setting, ns in zip(predicted["measurements"], (1000, 900, 600), strict=True):
            setting.update(samples_ns=[ns]*7, median_ns=ns)
        fast = call("optimize", id=source, request={"profile": predicted})
        assert fast["source"] == ids["fast"] and fast["proof"]["status"] == "proven"
        assert fast["stats"]["jit_links"] == fast["stats"]["solver_checks"] == 0
        assert call("optimize", id=source, request=dict(req, profile=predicted), error=True)["error"] == "profile"
        bad = deepcopy(predicted)
        bad["measurements"][-1]["source"] = ids["wrong"]
        assert call("optimize", id=source, request=dict(profile=bad), error=True)["error"] == "profile"
        bad = deepcopy(predicted)
        bad["measurements"][-1]["samples_ns"] = [1999] * 7
        assert call("optimize", id=source, request=dict(profile=bad), error=True)["error"] == "profile"

        hot_req = dict(req, objective="hot_path")
        hot = call("optimize", id=source, request=hot_req)
        assert hot["status"] == "optimized" and hot["proof"]["status"] == "proven"
        assert hot["hot"] == specialized["hot"] and hot["stats"]["solver_checks"] == 0
        stage(call, hot["changes"] + fast["changes"])
        rows = inputs + [[12, -9], [2**62, 2], [-(2**63), -1], [1, 0]]
        values = call("execute", id=source, inputs=rows)["results"]
        for plan in (hot, fast):
            execution = call("execute", id=plan["entry"], inputs=rows)
            assert execution["results"] == values and execution["resolutions"]
            assert call("explain", id=plan["manifest"])["cache_status"] == "current"
        validation = call("validate_translation", id=ids["fast"], request={"candidate": fast["entry"]})
        assert validation["status"] == "proven" and validation["resolutions"]["candidate"]
        other = next(x for x in run(root, cli, "version")["targets"] if x != validation["target"]["triple"])
        for sender, receiver in [(ids["fast"], fast["entry"]), (fast["entry"], ids["fast"])]:
            rejected = call("validate_translation", id=sender, request={"candidate": receiver},
                            triple=other, error=True)
            assert rejected["error"] in ("stale_profile", "profile")
        methods = analyses(call, ids, fast["entry"])
        reports = check_pins(call, methods)
        assert check_pins(call, methods) == reports
        warm = call("optimize", id=source, request=hot_req)
        assert warm["changes"] == [] and warm["artifact"] == hot["artifact"]
        assert warm["stats"]["query_executions"] == 0
        retime = deepcopy(report)
        changes = retime["measurements"][1]
        changes["samples_ns"] = [t+1 for t in changes["samples_ns"]]
        changes["median_ns"] += 1
        new = call("optimize", id=source, request=dict(profile=retime, objective="hot_path"))
        assert new["entry"] == hot["entry"] and new["stats"]["solver_checks"] == 0
        assert [x["op"] for x in new["changes"]] == ["graph.mutate"]
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=new["changes"])
        assert call("execute", tx=tx, id=hot["entry"], inputs=rows)["results"] == values
        call("abort", tx=tx)
        for node in [source, ids["fast"], fast["entry"], ids["other"]]:
            tx = call("begin")["tx"]
            call("mutate", tx=tx, id=node, body=["add", a, b])
            if node == ids["other"]:
                still = call("execute", tx=tx, id=fast["entry"], args=[7, 6])
                assert still["result"] == 42 and still["stats"]["query_executions"] == 0
            else:
                failure = call("execute", tx=tx, id=fast["entry"], args=[7, 6], error=True)
                assert failure["error"] in ("stale_profile", "profile"), failure
                if node == source:
                    check_pins(call, methods, tx=tx, error=True)
                    # The chosen body and its IR proof are unchanged. The source pin has expired.
                    stale = call("validate_translation", tx=tx, id=ids["fast"],
                                 request={"candidate": fast["entry"]}, error=True)
                    assert stale["error"] in ("stale_profile", "profile")
                    assert call("optimize", tx=tx, id=source, request=hot_req, error=True)["error"] == "stale_profile"
                if node == ids["fast"]:
                    assert call("execute", tx=tx, id=hot["entry"], args=[1, 2])["result"] == 2
            call("abort", tx=tx)
        for key, cases, argument, check, expected in [
            ("branch", [[True, 4], [True, -3], [False, 4]], 0, [False, 3], -3),
            ("tiny", [[2, 1], [2, -3], [2, 7]], 0, [-5, 6], -30),
            ("division", [[6, 2], [4, 2], [10, 2]], 1, [9, 3], 3),
        ]:
            p = call("profile", id=ids[key], inputs=cases, request={"argument": argument})
            q = call("optimize", id=ids[key], request={"profile": p["profile"], "objective": "hot_path"})
            assert q["status"] == "optimized", (p, q)
            stage(call, q["changes"])
            assert call("execute", id=q["entry"], args=check)["result"] == expected
        assert call("execute", id=q["entry"], args=[5, 0], error=True)["error"] == "division"
        for bad in ({"repetitions": 0}, {"repetitions": 1048577}, {"argument": 2},
                    {"specialize": False, "argument": 0}, {"minimum_percent": 120}):
            call("profile", id=source, inputs=inputs, request=bad, error=True)
        for key, row in (("effect", [7, 2]), ("division", [3, 0]), ("fast", [False, 1])):
            call("profile", id=ids[key], inputs=[row], error=True)

    with Client(mcp, db, "--no-cache") as client:
        assert check_pins(client.call, methods) == reports
        fresh = client.call("optimize", id=source, request=hot_req)
        assert fresh["artifact"] == hot["artifact"] and fresh["stats"]["query_reused"] == 0
        assert fresh["stats"]["solver_checks"] > 0 and fresh["stats"]["jit_links"] == 0
        assert client.call("execute", id=hot["entry"], inputs=rows)["results"] == values
    exe = root / "selected"
    run(root, cli, "build", db, "--root", fast["entry"], "--exe", exe)
    assert run(root, exe, "6", "7") == 42
    run(root, cli, "build", db, "-O2", "--root", fast["entry"], error="profile")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
