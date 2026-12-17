"""Compare the worker and arena proofs with an independent collection model."""

import argparse
import json
import random
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client, contract

KINDS = [("bytes", 1), ("string", 4), ({"vector": "i64"}, 8)]
MAX_BYTES = 128 * 1024**2
BUDGETS = (0, 48, 90, 96, 98, 100, 103, 114, 118, 123, 136, 157, 191, 211, 307, 1024, MAX_BYTES)


def generate(rng):
    capacities = [rng.randint(0, 4), rng.randint(0, 4)]
    steps = [("try_push", 0, 15), ("try_push", 1, 16), ("try_extend", 0, 0)]
    for _ in range(7):
        op = rng.choice(["try_reserve", "clear", "put", "try_push", "try_push", "try_extend"])
        if op == "try_reserve":
            value = rng.choice([0, 5, -1, 2**63 - 1, 13, 31])
        else:
            value = rng.randint(0, 255)
        steps.append((op, rng.randrange(2), value))
    return capacities, steps


def graph(kind, capacities, steps):
    observations = []
    for op, receiver, value in steps:
        x = ["local", receiver]
        y = ["local", 1 - receiver]
        live = ["gt", ["length", x], 0]
        last = ["sub", ["length", x], 1]
        if op == "clear":
            change = [op, x]
        elif op == "put":
            change = ["if", live, [op, x, last, value], -1]
        else:
            change = ["if", [op, x, y if op == "try_extend" else value], 1, 0]
        # An inline array evaluates operands in order. Observe the receiver
        # immediately after each operation, including a failed growth.
        observations.extend(
            [change, ["capacity", x], ["length", x], ["if", live, ["at", x, last], -1]]
        )
    observations.extend([["memory_peak"], ["memory_used"]])
    result = {"array": "i64", "length": len(observations)}
    body = ["mut", ["local", 1], ["mut", ["local", 1], ["array", *observations]]]
    for i, capacity in enumerate(capacities):
        fallback = ["literal", result, [-2 - i] * result["length"]]
        body = ["try_alloc", ["alloc", kind, capacity], body, fallback]
    return {"interface": {"params": [], "result": result}, "effects": ["memory"], "body": body}


def model(budget, stride, capacities, steps):
    # The outer allocation is borrowed first and ends up at local 1.
    caps = capacities.copy()
    used = 0
    for i in [1, 0]:
        charge = 48 + caps[i] * stride
        if used + charge > budget:
            return [-2 - i] * (4 * len(steps) + 2), used, 1 - i
        used += charge
    sequences = [[], []]
    observations = []
    for op, receiver, value in steps:
        items = sequences[receiver]
        capacity = caps[receiver]
        if op == "clear":
            items.clear()
            answer = 0
        elif op == "put":
            if items:
                items[-1] = value
            answer = len(items) or -1
        else:
            reserve = op == "try_reserve"
            tail = [] if reserve else [value] if op == "try_push" else sequences[1 - receiver]
            minimum = value if reserve else len(items) + len(tail)
            extra = (budget - used) // stride
            answer = int(0 <= minimum <= capacity + extra)
            if answer:
                if minimum > capacity:
                    if reserve:
                        target = minimum
                    else:
                        growth = capacity if extra >= capacity else (extra + 1) // 2
                        target = max(minimum, capacity + growth)
                    used += (target - capacity) * stride
                    caps[receiver] = target
                items.extend(tail)
        observations.extend([answer, caps[receiver], len(items), items[-1] if items else -1])
    # Capacity never decreases while both owners live. Both are released
    # after evaluating the array and before checking the postcondition.
    observations.extend([used, used])
    return observations, used, 2


def check(call, tx, fn, stride, caps, steps, wrong_at, cache):
    subject = call("create", tx=tx, kind="function", payload=fn)["id"]
    for budget in BUDGETS:
        expected, peak, allocations = model(budget, stride, caps, steps)
        observed = call("execute", tx=tx, id=subject, args=[], memory_bytes=budget)
        assert observed["result"] == expected, (budget, fn, observed, expected)
        assert observed["memory"] == {
            "peak_bytes": peak,
            "allocations": allocations,
            "budget_bytes": budget,
        }
        value = ["literal", fn["interface"]["result"], expected]
        match = ["eq", ["result"], value]
        released = ["eq", ["memory_used"], 0]
        post = ["and", match, ["and", ["eq", ["memory_peak"], peak], released]]
        pre = ["eq", ["memory_limit"], budget]
        claim = contract(subject, post, pre=pre)
        cid = call("create", tx=tx, kind="contract", payload=claim)["id"]
        proof = call("verify", tx=tx, id=cid, verbose=True)["results"][0]
        assert proof["status"] == "proven" and proof["details"]["memory_scope"] == "fresh_arena"
        if cache:
            repeat = call("verify", tx=tx, id=cid, verbose=True)
            assert repeat["results"][0] == proof and repeat["stats"]["solver_checks"] == 0
        if budget == wrong_at:
            # The opposite claim must produce the observed result at this
            # exact budget. An unsupported or indeterminate answer fails.
            opposite = contract(subject, ["not", match], pre=pre)
            bad = call("create", tx=tx, kind="contract", payload=opposite)["id"]
            failure = call("verify", tx=tx, id=bad, error=True, verbose=True)["results"][0]
            assert failure["status"] == "disproven", failure
            witness = failure["details"]["counterexample"]
            assert witness["canonical"] and witness["memory_bytes"] == budget
            assert witness["actual"] == observed["result"]


def run(options):
    rng = random.Random(options.seed)
    # A sequence of bulk copies can double the number of symbolic writes
    # at each step. Give these stress tests a separate solver allowance.
    flags = [
        "--structured-only",
        "--timeout-ms",
        "30000",
        "--memory-bytes",
        str(MAX_BYTES),
        "--solver-ms",
        "20000",
        "--solver-rlimit",
        "100000000",
    ]
    if options.no_cache:
        flags.append("--no-cache")
    if options.optimize:
        flags.append("-O2")
    with (
        tempfile.TemporaryDirectory() as work,
        Client(options.bin / "graph-mcp", Path(work) / "checks.sqlite", *flags) as client,
    ):
        for i in range(options.programs):
            kind, stride = KINDS[i % len(KINDS)]
            caps, steps = generate(rng)
            fn = graph(kind, caps, steps)
            tx = client.call("begin")["tx"]
            budget = BUDGETS[(i + 11) % len(BUDGETS)]
            try:
                check(client.call, tx, fn, stride, caps, steps, budget, not options.no_cache)
            except AssertionError as error:
                raise AssertionError((options.seed, i, kind, caps, steps)) from error
            client.call("abort", tx=tx)
    cases = options.programs * len(BUDGETS)
    print(
        json.dumps(
            {
                "seed": options.seed,
                "programs": options.programs,
                "proven": cases,
                "disproven": options.programs,
                "warm": 0 if options.no_cache else cases,
            }
        )
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--seed", type=int, default=9713)
    parser.add_argument("--programs", type=int, default=9)
    parser.add_argument("--no-cache", action="store_true")
    parser.add_argument("-O2", dest="optimize", action="store_true")
    arguments = parser.parse_args()
    if arguments.programs < 1:
        parser.error("--programs must be positive")
    run(arguments)
