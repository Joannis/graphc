"""Compare ordered host calls, byte output and values against a Python evaluator."""

import argparse
import json
import operator
import random
import tempfile
from pathlib import Path
from uuid import UUID

from differential import session, wrap

CAPS = {
    "io.next": {"params": [], "result": "i64"},
    "io.mix": {"params": ["i64", "i64"], "result": "i64"},
}
CASES = [[x, i % 4] for i, x in enumerate([0, 1, -1, 2**63 - 1, -(2**63), 10, -55, 114])]
OPS = {
    "add": operator.add,
    "sub": operator.sub,
    "mul": operator.mul,
    "bit_and": operator.and_,
    "bit_xor": operator.xor,
}


def mix(a, b):
    return ["external", "io.mix", a, b]


def send(a):
    return ["emit", ["bit_and", a, 255]]


def generate(rng):
    def expression(depth, local=False):
        if not depth:
            leaves = [
                ["arg", 0],
                ["byte", 0],
                ["external", "io.next"],
                rng.randint(-(2**63), 2**63 - 1),
            ]
            if local:
                leaves.extend([["local", 0], ["local", 1]])
            return rng.choice(leaves)
        a = expression(depth - 1, local)
        b = expression(depth - 1, local)
        return rng.choice(
            [
                mix(a, b),
                mix(send(a), b),
                [rng.choice(list(OPS)), a, b],
                ["if", ["lt", expression(0, local), 0], a, b],
                ["sub", send(a), send(b)],
            ]
        )

    # The outer call has a potentially effectful first argument and a
    # loop as its second. Reusing the frame too early changes its arguments.
    return mix(
        expression(2),
        [
            "fold",
            3,
            ["arg", 1],
            expression(2),
            mix(["local", 0], expression(2, True)),
        ],
    )


def evaluate(root, case, rows, output):
    def visit(expr, bindings=()):
        if isinstance(expr, int):
            return expr
        op, *args = expr
        if op == "arg":
            return CASES[case][args[0]]
        if op == "local":
            return bindings[args[0]]
        if op == "byte":
            return b"X"[args[0]]
        if op == "external":
            params = [visit(x, bindings) for x in args[1:]]
            # The reply changes even for repeated calls with identical inputs.
            sequence = 9743 * (len(rows) + 1) - case * 71
            value = (
                sequence if args[0] == "io.next" else sequence + params[0] * 137 - params[1] * 53
            )
            result = wrap(value)
            rows.append({"case": case, "name": args[0], "args": params, "result": result})
            return result
        if op == "if":
            return visit(args[1] if visit(args[0], bindings) else args[2], bindings)
        if op == "fold":
            count = visit(args[1], bindings)
            value = visit(args[2], bindings)
            for index in range(count):
                value = visit(args[3], (value, index) + bindings)
            return value
        left = visit(args[0], bindings)
        if op == "emit":
            output.append(left)
            return left
        right = visit(args[1], bindings)
        if op == "lt":
            return left < right
        return wrap(OPS[op](left, right))

    return visit(root)


def decode_output(page):
    data = page["data"]
    return data.encode() if isinstance(data, str) else bytes.fromhex(data["hex"])


def check(call, node, body, compiled):
    rows = []
    outputs = [bytearray() for _ in CASES]
    expected = [evaluate(body, case, rows, output) for case, output in enumerate(outputs)]
    replay = {"format": "graphc.replay/1", "capabilities": CAPS, "calls": rows}
    response = call("execute", id=node, inputs=CASES, input="X", replay=replay)
    assert response["results"] == expected, (node, body, expected, response["results"])
    assert list(map(decode_output, response["outputs"])) == outputs, (node, body)
    stats = response["stats"]
    assert stats["external_replayed"] == len(rows) and stats["external_calls"] == 0
    assert stats["compilation_executions"] == int(compiled)
    return len(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("--seed", type=int, default=851421)
    parser.add_argument("--programs", type=int, default=128)
    options = parser.parse_args()
    if options.programs < 1:
        parser.error("--programs must be positive")
    rng = random.Random(options.seed)
    programs = {}
    for _ in range(options.programs):
        body = generate(rng)
        programs[str(UUID(int=rng.getrandbits(128), version=4))] = body
    modes = [[], ["-O2"], ["-O2"], ["-O2", "--no-cache"]]
    interactions = 0
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "external.sqlite"
        for index, flags in enumerate(modes):
            with session(options.cli, db, "--timeout-ms", "20000", *flags) as call:
                if index == 0:
                    tx = call("begin")["tx"]
                    for node, body in programs.items():
                        payload = {
                            "interface": CAPS["io.mix"],
                            "effects": ["input", "output"],
                            "capabilities": CAPS,
                            "body": body,
                        }
                        call("create", tx=tx, kind="function", id=node, payload=payload)
                    call("commit", tx=tx)
                for node, body in programs.items():
                    interactions += check(call, node, body, compiled=index != 2)
    print(
        json.dumps(
            {
                "seed": options.seed,
                "programs": len(programs),
                "comparisons": len(modes) * len(programs) * len(CASES),
                "external_replayed": interactions,
            }
        )
    )


if __name__ == "__main__":
    main()
