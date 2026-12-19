"""Check whole-program resource bounds against the isolated execution worker."""

import argparse
import json
import random
import sys
import tempfile
from pathlib import Path

from verified_composition import EXAMPLES, FLAGS, Client, command, compose, stage

sys.path.insert(0, str(EXAMPLES / "stdlib"))
from bounds import two_words


def upper(item):
    return {k: v.get("upper") for k, v in item["resources"].items()}


def reject(client, request, **limits):
    for key, limit in limits.items():
        revised = request.get("constraints", {}) | {key: limit}
        failed = compose(client, dict(request, constraints=revised))
        assert not failed["changes"] and failed["status"] == "incompatible", failed
        issue = failed["obligations"][0]
        assert issue["code"] == "resource_bound_exceeded" and issue["detail"]["resource"] == key, (
            failed
        )


def structural(client, plan):
    assert plan["status"] == "compatible", plan
    assert [o["code"] for o in plan["obligations"]] == ["end_to_end_behavior_unproved"]
    assert [e["status"] for e in plan["evidence"]] == ["passed"]
    assert plan["resolution"]["manifest"]["contract"] is None
    tx = client.call("begin")["tx"]
    client.call("batch", tx=tx, changes=plan["changes"])
    return tx


def writers(client):
    request = two_words()
    plan = compose(client, request)
    assert plan["status"] == "compatible" and not plan["obligations"], plan
    assert plan["domain"] == {"memory_bytes": 50}
    assert [s["strategy"] for s in plan["steps"]] == ["buffered"] * 2
    assert upper(plan) == {
        "allocations": 2,
        "auxiliary_memory": 50,
        "call_depth": 2,
        "calls": 2,
        "comparisons": 0,
        "complexity": "constant",
        "execution_steps": 47,
        "input_storage": 0,
        "loop_iterations": 0,
        "memory_complexity": "constant",
        "output_bytes": 4,
        "temporary_memory": 50,
    }
    manifest = plan["resolution"]["manifest"]
    assert manifest["format"] == "graphc.resolution/3"
    assert manifest["bounds"] == plan["resource_evidence"]
    assert manifest["bounds"]["model"] == "graphc.bounds/1"
    assert manifest["steps"][0] == manifest["steps"][1]
    proof = plan["evidence"][0]["details"]
    assert proof["memory_scope"] == "fresh_arena"
    assert proof["expanded_obligations"] == [manifest["steps"][0]["evidence"][0]["obligation"]]
    warm = compose(client, request)
    assert warm["resolution"] == plan["resolution"] and warm["changes"] == plan["changes"]
    for stats in (warm["stats"], warm["plan_stats"]):
        assert stats["solver_checks"] == stats["test_executions"] == 0
    # A passing integration fixture is not a unit fixture under the tested policy.
    integration = compose(client, request | {"test": request["test"] | {"suite": "integration"}})
    assert integration["obligations"] == [{"code": "wrapper_test_required"}], integration
    tx = client.call("begin")["tx"]
    client.call("batch", tx=tx, changes=integration["changes"])
    pin = {k: integration["resolution"][k] for k in ("id", "revision")}
    replayed = client.call("stdlib.specialize", tx=tx, request={"resolution": pin})
    assert replayed["obligations"] == integration["obligations"]
    client.call("add_test", tx=tx, subject=integration["entry"], **request["test"])
    updated = client.call("stdlib.specialize", tx=tx, request={"resolution": pin})
    assert updated["resolution"] == pin and not updated["obligations"]
    client.call("abort", tx=tx)
    reject(
        client,
        request,
        allocations=1,
        maximum_auxiliary_memory=49,
        output_bytes=3,
        max_execution_steps=46,
        calls=1,
        call_depth=1,
    )
    for replacement in [
        {"memory_bytes": 49},
        {"ensures": ["eq", ["memory_peak"], 100]},
        {"ensures": ["eq", ["memory_used"], 50]},
        {"ensures": ["eq", ["output_length"], 2]},
    ]:
        invalid = compose(client, request | replacement)
        assert not invalid["changes"] and invalid["status"] != "compatible", invalid
        assert invalid["obligations"][0]["code"] == "unestablished_composition", invalid
    stage(client, plan, commit=True)
    words = [0, 1, 255, 256, 32767, 32768, 65535]
    pairs = [[x, y] for x in words for y in words]
    result = client.call("execute", id=plan["entry"], inputs=pairs, memory_bytes=50)
    assert result["results"] == [2] * len(pairs)
    for row, pair, measured in zip(result["outputs"], pairs, result["memory"], strict=True):
        expected = b"".join(x.to_bytes(2, "big") for x in pair)
        data = row["data"]
        observed = data.encode() if isinstance(data, str) else bytes.fromhex(data["hex"])
        assert observed == expected
        assert measured == {"allocations": 2, "budget_bytes": 50, "peak_bytes": 50}
    short = client.call("execute", id=plan["entry"], args=[0, 0], memory_bytes=49, error=True)
    assert short["error"] == "stale_resolution", short
    return plan


def scan(client):
    # The same immutable input is read twice by one generic instance.
    step = {
        "capability": "collection.prefix_at_least",
        "args": [["arg", 0], ["arg", 1]],
        "constraints": {"loop_iterations": 16, "allocations": 0, "input_storage": 0},
        "evidence": ["execution_analysis"],
    }
    request = {
        "params": [{"vector": "i16"}, "i16"],
        "output": {"ok": "i64", "error": {"enum": ["overflow"]}},
        "effects": ["memory.read"],
        "steps": [
            step,
            step,
            {"capability": "math.checked_sub", "args": [["step", 0], ["step", 1]]},
        ],
        "ensures": ["eq", ["result"], ["ok", {"enum": ["overflow"]}, 0]],
        "test": {"args": [[-5, 0, -6], -4], "expected": {"ok": 0}},
        "evidence": ["formal_proof", "resource_analysis"],
        "sizes": {"arguments": [16, None]},
        "memory_bytes": 176,
        "constraints": {
            "loop_iterations": 32,
            "allocations": 1,
            "auxiliary_memory": 176,
            "complexity": "linear",
            "memory_complexity": "linear",
        },
    }
    plan = compose(client, request)
    assert not plan["obligations"] and len(plan["instantiations"]) == 1, plan
    assert plan["domain"] == {"memory_bytes": 176, "sizes": {"arguments": [16, None]}}
    assert (
        plan["steps"][0]["checks"]["contract"]["theorem"]
        == plan["steps"][1]["checks"]["contract"]["theorem"]
    )
    cost = upper(plan)
    assert cost["calls"] == 3 and cost["input_storage"] == cost["auxiliary_memory"] == 176
    assert cost["temporary_memory"] == 0 and cost["allocations"] == 1
    assert cost["loop_iterations"] == 32 and cost["complexity"] == "linear"
    # One additional node constructs the checked difference's Result.
    assert cost["execution_steps"] == 454 and cost["comparisons"] == 67, cost
    for call in plan["steps"][:2]:
        limits = call["call_resources"]
        assert limits["loop_iterations"]["upper"] == 16
        assert limits["allocations"]["upper"] == limits["input_storage"]["upper"] == 0
    # A limit on just the second use has to be checked at that precise site.
    revised = list(request["steps"])
    revised[1] = step | {"constraints": {"loop_iterations": 15}}
    invalid = compose(client, request | {"steps": revised})
    assert invalid["status"] == "incompatible" and not invalid["changes"]
    assert invalid["obligations"][0]["detail"] == {
        "step": 1,
        "resource": "loop_iterations",
        "upper": 16,
        "maximum": 15,
    }
    reject(
        client,
        request,
        loop_iterations=31,
        allocations=0,
        auxiliary_memory=175,
        complexity="constant",
        memory_complexity="constant",
        comparisons=66,
    )
    stage(client, plan, commit=True)
    rng = random.Random(512)
    rows = [[[rng.randint(-32768, 32767) for _ in range(n)], 17] for n in range(17)]
    result = client.call("execute", id=plan["entry"], inputs=rows, memory_bytes=176)
    assert result["results"] == [{"ok": 0}] * len(rows)
    assert [x["peak_bytes"] for x in result["memory"]] == [48 + n * 8 for n in range(17)]
    assert all(x["allocations"] == 1 for x in result["memory"])
    over = client.call("execute", id=plan["entry"], args=[[0] * 17, 1], error=True)
    assert over["error"] == "assertion", over
    return plan


def heap(client):
    array = {"vector": "i64"}
    limits = {
        "comparisons": 240,
        "time_complexity": "n_log_n",
        "allocations": 1,
        "max_auxiliary_memory_bytes": 208,
        "temporary_memory": 0,
    }
    request = {
        "input": array,
        "output": array,
        "sizes": {"arguments": [20]},
        "memory_bytes": 208,
        "constraints": limits,
        "evidence": ["complexity_analysis", "execution_analysis", "memory_analysis"],
        "objectives": ["minimize_complexity", "minimize_execution_steps"],
    }
    choice = client.call("stdlib.select_implementation", request=request)
    selected = choice["selected"]
    assert selected and selected["strategy"] == "heapsort", choice
    costs = upper(selected)
    assert costs["complexity"] == "n_log_n" and costs["comparisons"] == 240
    assert selected["resources"]["complexity"]["log_power"] == 1
    evidence = client.call(
        "stdlib.get_evidence", id=selected["id"], sizes=request["sizes"], verbose=True
    )
    assert evidence["stats"]["query_executions"] == 0
    item = evidence["items"][0]["resource_evidence"]
    assert item["artifact"] == selected["resource_evidence"]["artifact"]
    for bound in [
        {"time_complexity": "linear"},
        {"comparisons": 239},
        {"input_storage": 207},
        {"allocations": 0},
        {"max_latency_ns": 100000},
    ]:
        invalid = client.call(
            "stdlib.select_implementation", request=request | {"constraints": bound}
        )
        assert invalid["selected"] is None and invalid["obligations"], invalid
    # The wrapper adds a length check to the 240-comparison heap bound.
    reject(client, request, comparisons=240)
    request["constraints"] = limits | {"comparisons": 241}
    numbers = list(range(19, -1, -1))
    program = compose(client, request | {"test": {"args": [numbers], "expected": sorted(numbers)}})
    tx = structural(client, program)
    assert upper(program)["comparisons"] == 241
    actual = client.call("execute", id=program["entry"], tx=tx, args=[numbers], memory_bytes=208)
    assert actual["result"] == sorted(numbers)
    assert actual["memory"]["allocations"] == 1 and actual["memory"]["peak_bytes"] == 208
    client.call("abort", tx=tx)


def retained(client):
    # The decoded string is still live while the next call builds its result.
    request = {
        "params": [{"view": "bytes"}],
        "output": "bytes",
        "steps": [
            {"capability": "encoding.utf8_decode", "args": [["arg", 0]]},
            {"capability": "encoding.utf8_encode", "args": [["step", 0]]},
        ],
        "evidence": ["memory_analysis"],
        "sizes": {"arguments": [12]},
        "memory_bytes": 298,
        "constraints": {"max_allocations": 3, "complexity": "linear", "auxiliary_memory": 298},
        "test": {"args": [{"hex": "616263"}], "expected": {"hex": "616263"}},
    }
    plan = compose(client, request)
    tx = structural(client, plan)
    cost = upper(plan)
    assert (
        cost["allocations"] == 3
        and cost["temporary_memory"] == 238
        and cost["auxiliary_memory"] == 298
    )
    for data in ("", "abcdefghijkl", "🍊🐨🐈", "naïve", "é\0"):
        encoded = {"hex": data.encode().hex()}
        actual = client.call("execute", id=plan["entry"], tx=tx, args=[encoded], memory_bytes=298)
        assert actual["result"] == encoded
        assert actual["memory"]["allocations"] == 3
        assert actual["memory"]["peak_bytes"] <= cost["auxiliary_memory"]
    client.call("abort", tx=tx)
    reject(client, request, max_allocations=2, auxiliary_memory=297, loop_iterations=23)
    # Keep the decoded owner alive until the suffix has borrowed it. Both
    # calls count towards the same bound even though we return the first.
    selected = request | {
        "result_step": 0,
        "output": "string",
        "test": {"args": [{"hex": "616263"}], "expected": "abc"},
    }
    earlier = compose(client, selected)
    tx = structural(client, earlier)
    manifest = earlier["resolution"]["manifest"]
    assert manifest["format"] == "graphc.resolution/4"
    assert manifest["bounds"] == earlier["resource_evidence"]
    actual = client.call(
        "execute", id=earlier["entry"], tx=tx, args=[{"hex": "c2a2"}], memory_bytes=298
    )
    assert actual["result"] == "¢" and actual["memory"]["allocations"] == 3
    replayed = client.call("stdlib.compose", tx=tx, request={"resolution": earlier["resolution"]})
    assert replayed["replayed"] and replayed["result_step"] == 0
    assert replayed["selections"][0]["bounds"] == manifest["bounds"]
    client.call("abort", tx=tx)
    reject(client, selected, max_allocations=2, auxiliary_memory=297)


def growth(client):
    # The initial reservation is neither a maximum nor the live length.
    # Switch from single pushes to bulk extensions partway through a loop.
    count, source, split = (["arg", i] for i in range(3))
    buf = ["local", 2]
    append = ["if", ["lt", ["local", 1], split], ["push", buf, 65], ["extend", buf, source]]
    repeat = ["fold", 16, count, 0, append]
    prefix = "<div>🌐"
    payload = {
        "interface": {"params": ["i64", {"view": "bytes"}, "i64"], "result": "i64"},
        "effects": ["memory", "output"],
        "body": [
            "let",
            ["alloc", "bytes", 3],
            [
                "let",
                ["mut", ["local", 0], repeat],
                ["add", ["emit_text", prefix], ["emit_bytes", ["local", 1]]],
            ],
        ],
    }
    tx = client.call("begin")["tx"]
    subject = client.call("create", tx=tx, kind="function", payload=payload)["id"]
    # Two descriptors, input import and capacity of the growing local block.
    limits = [(0, 0, 99), (1, 0, 99), (2, 1, 100), (2, 2, 104), (7, 3, 139), (16, 9, 391)]
    cases = 0
    for n, length, peak in limits:
        sizes = {"arguments": [n, length, None]}
        estimate = client.call("stdlib.estimate_resources", id=subject, tx=tx, sizes=sizes)
        cost = upper(estimate["items"][0])
        assert cost["auxiliary_memory"] == peak and cost["allocations"] == 2, cost
        assert cost["loop_iterations"] == n
        assert cost["output_bytes"] == len(prefix.encode()) + n * max(1, length)
        if n == 16:
            assert cost["complexity"] == cost["memory_complexity"] == "quadratic"
        rows = [
            [i, {"hex": "61" * k}, at]
            for i in sorted({0, min(1, n), n})
            for k in range(length + 1)
            for at in sorted({0, i // 2, i})
        ]
        run = client.call("execute", tx=tx, id=subject, inputs=rows, memory_bytes=peak)
        cases += len(rows)
        for args, result, page, observed in zip(
            rows, run["results"], run["outputs"], run["memory"], strict=True
        ):
            i, data, at = args
            want = prefix.encode() + b"A" * at + bytes.fromhex(data["hex"]) * (i - at)
            assert result == len(want) <= cost["output_bytes"]
            if "next" in page:
                page = client.call("output", digest=page["digest"])
            assert page["data"].encode() == want
            assert observed["peak_bytes"] <= peak and observed["allocations"] == 2
    client.call("abort", tx=tx)
    return cases


def replay(client, plan, baseline, fresh):
    chosen = client.call("stdlib.specialize", request={"resolution": plan["resolution"]})
    assert chosen["replayed"] and not chosen["changes"]
    assert chosen["domain"] == plan["domain"] and not chosen["obligations"]
    seen = client.call("stdlib.estimate_resources", id=plan["entry"], verbose=True)
    assert seen["items"][0]["resources"] == plan["resources"]
    assert seen["items"][0]["resource_evidence"] == plan["resource_evidence"]
    row = client.call(
        "stdlib.get_evidence", request={"id": plan["entry"], "verify": True}, verbose=True
    )["items"][0]
    assert row["resource_evidence"]["key"] == plan["resource_evidence"]["key"]
    assert row["resource_evidence"]["status"] == "derived"
    assert {item["status"] for item in row["records"]} == {"passed", "proven"}
    assert {item["key"] for item in row["records"]} == {item["key"] for item in plan["evidence"]}
    unsupported = client.call(
        "stdlib.estimate_resources", id=plan["entry"], constraints={"latency_ns": 10}
    )["items"][0]
    assert unsupported["obligations"][0]["code"] == "resource_bound_unknown"
    compiled = client.call("compile", id=plan["entry"], verbose=True)
    assert compiled["resolutions"] == baseline["resolutions"] == chosen["selections"]
    assert compiled["items"] == baseline["items"]
    for stats in (compiled["stats"], seen["stats"]):
        runs = stats["queries"]["library_bounds"]
        assert (runs["executed"] > 0) == fresh
        if not fresh:
            assert runs["reused"] > 0
    assert (compiled["stats"]["compilation_executions"] > 0) == fresh
    assert (compiled["stats"]["solver_checks"] > 0) == fresh


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    binaries = parser.parse_args().bin
    mcp = binaries / "graph-mcp"
    with tempfile.TemporaryDirectory() as work:
        db = command(binaries / "graphc", "init", work, "--jobs", "2")["database"]
        with Client(mcp, db, *FLAGS) as client:
            growth_cases = growth(client)
            writer = writers(client)
            heap(client)
            retained(client)
            scan_plan = scan(client)
            runs = [(p, client.call("compile", id=p["entry"])) for p in (writer, scan_plan)]
        for fresh in (False, True):
            with Client(mcp, db, *FLAGS, *(["--no-cache"] if fresh else [])) as client:
                for plan, baseline in runs:
                    replay(client, plan, baseline, fresh)
        print(
            json.dumps(
                {
                    "two_writes": upper(writer),
                    "shared_vector": upper(scan_plan),
                    "replayed": len(runs),
                    "growth_cases": growth_cases,
                }
            )
        )


if __name__ == "__main__":
    main()
