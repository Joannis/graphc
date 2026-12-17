"""Cross-check arithmetic and every numeric cast against integer and IEEE oracles."""

import argparse
import operator
import random
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client

ops = {
    "add": operator.add,
    "sub": operator.sub,
    "mul": operator.mul,
    "div": operator.truediv,
    "eq": operator.eq,
    "ne": operator.ne,
    "gt": operator.gt,
    "ge": operator.ge,
    "lt": operator.lt,
    "le": operator.le,
}
extra = ["rem", "shl", "ashr", "lshr", "bit_and", "bit_or", "bit_xor"]
types = [f"{kind}{bits}" for kind in ("i", "u") for bits in (8, 16, 32, 64)] + ["f32", "f64"]


def program(t):
    fields = {op: t if op in ("add", "sub", "mul", "div") else "bool" for op in ops}
    if not t.startswith("f"):
        fields.update(dict.fromkeys(extra, t))
    members = {key: [key, ["arg", 0], ["arg", 1]] for key in fields}
    for target in types:
        fields[target] = target
        members[target] = ["cast", target, ["arg", 2]]
    return {
        "op": "graph.create",
        "args": {
            "kind": "function",
            "id": "$" + t,
            "payload": {
                "interface": {"params": [t, t, t], "result": {"record": fields}},
                "effects": [],
                "body": ["record", members],
            },
        },
    }


def integers(t, rng, exhaustive):
    bits = int(t[1:])
    modulus = 1 << bits
    sign = modulus // 2
    low = -sign if t.startswith("i") else 0
    high = low + modulus - 1
    edges = [0, 1, 2, bits - 1, bits, high - 1, high, low + 1, low, max(low, -1)]

    def wrap(value):
        return (value - low) % modulus + low

    def expected(x, y):
        quotient = (abs(x) // abs(y)) * (-1 if (x < 0) != (y < 0) else 1)
        shift = y % bits
        result = {key: f(x, y) for key, f in ops.items() if key != "div"}
        result.update(
            div=quotient,
            rem=x - quotient * y,
            shl=x << shift,
            ashr=((x + sign) % modulus - sign) >> shift,
            lshr=(x % modulus) >> shift,
            bit_and=x & y,
            bit_or=x | y,
            bit_xor=x ^ y,
        )
        return {key: n if isinstance(n, bool) else wrap(n) for key, n in result.items()}

    invalid = [[low, 0], [high, 0]]
    if low < 0:
        invalid.append([low, -1])
    if exhaustive and bits == 8:
        rows, invalid = [], []
        for x in range(low, high + 1):
            for y in range(low, high + 1):
                trap = y == 0 or (x == low and y == -1)
                (invalid if trap else rows).append([x, y])
        return rows, [expected(x, y) for x, y in rows], invalid
    rows = [[x, y] for x in edges for y in edges if y and [x, y] not in invalid]
    while len(rows) < 256:
        x, y = rng.randint(low, high), rng.randint(low, high)
        if y and [x, y] not in invalid:
            rows.append([x, y])
    return rows, [expected(x, y) for x, y in rows], invalid


def floating(t, rng):
    def rounded(x):
        if t == "f32" and not isinstance(x, bool):
            x = struct.unpack(">f", struct.pack(">f", x))[0]
        return x

    smallest = 2.0 ** (-149 if t == "f32" else -1074)
    rows = [[0.0, -1.0], [smallest, -2.0], [3 * smallest, 2.0], [1.0, -3.0]]
    # Inputs of moderate exponent leave room for every product and quotient.
    while len(rows) < 256:
        rows.append([rounded(rng.uniform(-1, 1) * 2.0 ** rng.randint(-40, 40)) for _ in range(2)])
    expected = [{name: rounded(f(x, y)) for name, f in ops.items()} for x, y in rows]
    return rows, expected, [[1.0, -0.0]]


def convert(target, x):
    if target == "f64":
        return float(x)
    if target == "f32":
        if isinstance(x, int):
            # Use exact integers at binary32 midpoints. Rounding to Python's
            # binary64 first can lose the bit that breaks a tie.
            step = 1 << max(abs(x).bit_length() - 24, 0)
            q, r = divmod(x, step)
            if 2 * r > step or (2 * r == step and q % 2):
                q += 1
            return float(q * step)
        return struct.unpack(">f", struct.pack(">f", x))[0]
    modulus = 1 << int(target[1:])
    low = -(modulus // 2) if target.startswith("i") else 0
    return (int(x) - low) % modulus + low


def cases_for(t, rng, exhaustive):
    rows, expected, traps = floating(t, rng) if t.startswith("f") else integers(t, rng, exhaustive)
    if t.startswith("f"):
        # Truncation must fit all eight integer types in the same record.
        inputs = [-0.75, 0.0, 0.5, 1.5, 127.875]
        inputs += [rng.uniform(-0.75, 127.875) for _ in range(len(rows) - len(inputs))]
        inputs = [convert(t, x) for x in inputs]
    elif t in ("i8", "u8"):
        inputs = [convert(t, x) for x in range(len(rows))]
    else:
        inputs = [row[0] for row in rows]
        if t in ("i64", "u64"):
            exponent = 62 if t == "i64" else 63
            midpoint = (1 << exponent) + (1 << (exponent - 24))
            inputs[:3] = [midpoint - 1, midpoint, midpoint + 1]
    for row, result, x in zip(rows, expected, inputs, strict=True):
        row.append(x)
        result.update({target: convert(target, x) for target in types})
    return rows, expected, [[*row, 0] for row in traps]


def run(server, db, exhaustive):
    rng = random.Random(301823)
    cases = {t: cases_for(t, rng, exhaustive) for t in types}
    with Client(server, db, "--structured-only") as client:
        tx = client.call("begin")["tx"]
        ids = client.call("batch", tx=tx, changes=[program(t) for t in types])["refs"]
        client.call("commit", tx=tx)
    for warm, flags in [
        (False, []),
        (False, ["-O2"]),
        (True, ["-O2"]),
        (False, ["-O2", "--no-cache"]),
    ]:
        with Client(server, db, "--structured-only", *flags) as client:
            for t, (rows, expected, traps) in cases.items():
                for start in range(0, len(rows), 256):
                    page = slice(start, start + 256)
                    result = client.call("execute", id=ids[t], inputs=rows[page])
                    for args, got, wanted in zip(
                        rows[page], result["results"], expected[page], strict=True
                    ):
                        assert got == wanted, (flags, t, args, got, wanted)
                        for key, item in wanted.items():
                            assert type(got[key]) is type(item), (flags, t, key, got[key])
                    if "--no-cache" in flags:
                        assert result["stats"]["query_reused"] == 0
                    elif warm or start:
                        assert result["stats"]["compilation_executions"] == 0
                if warm:
                    continue
                for args in traps:
                    report = client.call("execute", id=ids[t], args=args, error=True)
                    assert (
                        report["error"] == "division" and report["location"]["operation"] == "div"
                    )


cli = argparse.ArgumentParser()
cli.add_argument("--bin", type=Path, required=True)
cli.add_argument("--exhaustive", action="store_true", help="try all i8 and u8 operand pairs")
options = cli.parse_args()
with tempfile.TemporaryDirectory() as work:
    run(options.bin / "graph-mcp", Path(work) / "arithmetic.sqlite", options.exhaustive)
