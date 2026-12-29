"""Compare the worker and arena proofs with an independent collection model."""

import argparse
import json
import random
import sys
import tempfile
from functools import partial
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
    # RFC 0170: explicit string owners start compact and widen independently.
    widths = [1 if stride == 4 else stride] * 2
    caps = capacities.copy()
    used = 0
    for i in [1, 0]:
        charge = 48 + caps[i] * widths[i]
        if used + charge > budget:
            return [-2 - i] * (4 * len(steps) + 2), used, 1 - i
        used += charge
    sequences = [[], []]
    observations = []
    for op, receiver, value in steps:
        items = sequences[receiver]
        capacity = caps[receiver]
        width = widths[receiver]
        if op == "clear":
            items.clear()
            answer = 0
        elif op == "put":
            if items:
                if stride == 4 and width == 1 and value >= 128:
                    used += capacity * 3
                    if used > budget:
                        # Unlike try_push, put has no recoverable failure result.
                        return None, None, None
                    widths[receiver] = 4
                items[-1] = value
            answer = len(items) or -1
        else:
            reserve = op == "try_reserve"
            tail = [] if reserve else [value] if op == "try_push" else sequences[1 - receiver]
            minimum = value if reserve else len(items) + len(tail)
            if stride == 4 and tail:
                if (op == "try_push" and value >= 128) or (
                    op == "try_extend" and widths[1 - receiver] == 4
                ):
                    width = 4
            # Reserve promotion and growth atomically, retaining width on failure.
            promotion = (width - widths[receiver]) * capacity
            extra = (budget - used - promotion) // width
            answer = int(extra >= 0 and 0 <= minimum <= capacity + extra)
            if answer:
                used += promotion
                widths[receiver] = width
                if minimum > capacity:
                    if reserve:
                        target = minimum
                    else:
                        growth = capacity if extra >= capacity else (extra + 1) // 2
                        target = max(minimum, capacity + growth)
                    used += (target - capacity) * width
                    caps[receiver] = target
                items.extend(tail)
        observations.extend([answer, caps[receiver], len(items), items[-1] if items else -1])
    # Capacity never decreases while both owners live. Both are released
    # after evaluating the array and before checking the postcondition.
    observations.extend([used, used])
    return observations, used, 2


def table_program(rng, mapped):
    kind = {"map": ["i64", "i64"]} if mapped else {"set": "i64"}
    stride = 24 if mapped else 16
    order = [0, -3, 4, 17]
    rng.shuffle(order)
    operations = [
        ("try_insert", order[0]),
        ("try_insert", order[1]),
        ("try_insert", order[0]),  # replacement with no spare capacity
        ("try_insert", order[2]),
        ("sort", order[0]),
        ("remove", order[1]),
        ("try_insert", order[3]),
        ("remove", order[1]),  # already absent
        ("sort", order[3]),
    ]
    steps = [(op, key, rng.randint(-80, 80)) for op, key in operations]
    table = ["local", 0]
    element = ["local", 1]
    key_at = ["field", element, "key"] if mapped else element
    value_at = ["field", element, "value"] if mapped else 0
    # Observe the dense row order as well as independent hashed lookups.
    row = ["add", ["mul", key_at, 1000], value_at]
    checksum = ["each", table, 0, ["add", ["mul", ["local", 0], 103], row]]
    observations = []
    for op, key, value in steps:
        if op == "sort":
            change = [op, table]
        else:
            action = [op, table, key]
            if op == "try_insert" and mapped:
                action.append(value)
            change = ["if", action, 1, 0]
        lookup = ["get_or", table, key, -999] if mapped else ["if", ["contains", table, key], 1, 0]
        observations.extend([change, ["capacity", table], ["length", table], lookup, checksum])
    observations.extend([["memory_peak"], ["memory_used"]])
    result = {"array": "i64", "length": len(observations)}
    failure = [-1] * len(observations)
    body = [
        "try_alloc",
        ["alloc", kind, 0],
        ["mut", table, ["array", *observations]],
        ["literal", result, failure],
    ]
    fn = {"interface": {"params": [], "result": result}, "effects": ["memory"], "body": body}

    def reference(budget):
        if budget < 48:
            return failure, 0, 0
        keys, values, output = [], {}, []
        capacity = 0
        for op, key, value in steps:
            if op == "sort":
                keys.sort()
                answer = len(keys)
            elif op == "remove":
                answer = int(key in keys)
                if answer:
                    keys[keys.index(key)] = keys[-1]
                    keys.pop()
                    del values[key]
            else:
                minimum = len(keys) + int(key not in keys)
                available = (budget - 48) // stride
                answer = int(minimum <= available)
                if answer:
                    if minimum > capacity:
                        extra = available - capacity
                        growth = capacity if extra >= capacity else (extra + 1) // 2
                        capacity = max(minimum, capacity + growth)
                    if key not in keys:
                        keys.append(key)
                    values[key] = value if mapped else 0
            found = values.get(key, -999) if mapped else int(key in keys)
            total = 0
            for existing in keys:
                total = total * 103 + existing * 1000 + values[existing]
            output.extend([answer, capacity, len(keys), found, total])
        peak = 48 + capacity * stride
        return output + [peak, peak], peak, 1

    return fn, reference


def check(call, tx, fn, reference, wrong_at, cache):
    subject = call("create", tx=tx, kind="function", payload=fn)["id"]
    guards = 0
    if reference(wrong_at)[0] is None:
        wrong_at = MAX_BYTES
    for budget in BUDGETS:
        expected, peak, allocations = reference(budget)
        pre = ["eq", ["memory_limit"], budget]
        if expected is None:
            guards += 1
            err = call("execute", tx=tx, id=subject, args=[], memory_bytes=budget, error=True)
            assert err["error"] == "allocation" and err["location"]["operation"] == "put", err
            claim = contract(subject, True, pre=pre)
            cid = call("create", tx=tx, kind="contract", payload=claim)["id"]
            proof = call("verify", tx=tx, id=cid, error=True, verbose=True)["results"][0]
            assert proof["status"] == "disproven" and proof["details"]["memory_scope"] == "fresh_arena"
            witness = proof["details"]["counterexample"]
            assert witness["canonical"] and witness["memory_bytes"] == budget
            assert witness["reason"] == "allocation" and witness["location"] == err["location"]
            if cache:
                repeat = call("verify", tx=tx, id=cid, error=True, verbose=True)
                assert repeat["results"][0] == proof and repeat["stats"]["solver_checks"] == 0
            continue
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
    return guards


def run(options):
    guards = 0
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
            if options.tables:
                fn, reference = table_program(rng, i % 2 == 0)
            else:
                kind, stride = KINDS[i % len(KINDS)]
                caps, steps = generate(rng)
                fn = graph(kind, caps, steps)

                reference = partial(model, stride=stride, capacities=caps, steps=steps)

            tx = client.call("begin")["tx"]
            budget = BUDGETS[(i + 11) % len(BUDGETS)]
            try:
                guards += check(client.call, tx, fn, reference, budget, not options.no_cache)
            except AssertionError as error:
                raise AssertionError((options.seed, i, fn)) from error
            client.call("abort", tx=tx)
    cases = options.programs * len(BUDGETS)
    print(
        json.dumps(
            {
                "seed": options.seed,
                "programs": options.programs,
                "proven": cases - guards,
                "disproven": options.programs + guards,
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
    parser.add_argument(
        "--tables", action="store_true", help="exercise mutable maps, sets and sorting"
    )
    parser.add_argument("-O2", dest="optimize", action="store_true")
    arguments = parser.parse_args()
    if arguments.programs < 1:
        parser.error("--programs must be positive")
    run(arguments)
