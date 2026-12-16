"""Independent arithmetic oracle for generated closed, typed expression trees."""
import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import random
import subprocess
import tempfile
import uuid

I, B = "i64", "bool"
PARAMS = [I, I, B, I, B, I, B, I]
IMIN, IMAX = -(1 << 63), (1 << 63) - 1
EDGES = [0, 1, -1, IMIN, IMAX, IMIN + 1, IMAX - 1, -2, 2, 3037000500, -3037000500]
INT_OPS = ["add", "sub", "mul", "div", "rem", "if"]
BOOL_OPS = ["eq", "ne", "lt", "le", "gt", "ge", "and", "or", "not", "if"]


def wrap(n):
    return (n - IMIN) % (1 << 64) + IMIN


def evaluate(expr, args):
    if not isinstance(expr, list):
        return expr
    op, *kids = expr
    if op == "arg":
        return args[kids[0]]
    left = evaluate(kids[0], args)
    if op == "if":
        return evaluate(kids[1] if left else kids[2], args)
    if op == "not":
        return not left
    if op == "assert":
        assert left is True
        return evaluate(kids[1], args)
    right = evaluate(kids[1], args)
    if op in ("div", "rem"):
        assert right and (left, right) != (IMIN, -1)
        # Python floor division differs from the native signed operation.
        magnitude = abs(left) // abs(right)
        quotient = -magnitude if (left < 0) != (right < 0) else magnitude
        return quotient if op == "div" else left - quotient * right
    operations = {
        "add": lambda: wrap(left + right), "sub": lambda: wrap(left - right),
        "mul": lambda: wrap(left * right), "and": lambda: left and right,
        "or": lambda: left or right, "eq": lambda: left == right, "ne": lambda: left != right,
        "lt": lambda: left < right, "le": lambda: left <= right,
        "gt": lambda: left > right, "ge": lambda: left >= right,
    }
    return operations[op]()


def generate(rng, ty, depth, op=None):
    if depth == 0:
        if rng.randrange(3):
            return ["arg", rng.choice([i for i, t in enumerate(PARAMS) if t == ty])]
        return rng.choice(EDGES) if ty == I else rng.choice([True, False])
    op = op or rng.choice(INT_OPS if ty == I else BOOL_OPS)
    def sub(kind):
        return generate(rng, kind, depth - 1)
    if op == "not":
        return [op, sub(B)]
    if op == "if":
        return [op, sub(B), sub(ty), sub(ty)]
    if op in ("div", "rem"):
        denom = rng.choice([-3, 2, 7, IMIN, IMAX, ["if", ["lt", ["arg", 1], 2], -7, ["arg", 1]]])
        return [op, sub(I), denom]
    kind = rng.choice([B, I]) if op in ("eq", "ne") else B if op in ("or", "and") else I
    return [op, sub(kind), sub(kind)]


def inputs(rng):
    for i in range(256):
        def scalar(j, ty):
            if ty == B:
                return bool((i >> (j % 4)) & 1)
            if i < len(EDGES):
                return EDGES[(i + j) % len(EDGES)]
            return rng.randint(IMIN, IMAX)
        yield [scalar(j, ty) for j, ty in enumerate(PARAMS)]


def exact_args(values):
    pre = True
    for i, v in enumerate(values):
        pre = ["and", pre, ["eq", ["arg", i], v]]
    return pre


def fixture(seed):
    rng = random.Random(seed)
    rows = list(inputs(rng))
    changes, checks = [], []

    def node(kind, payload):
        key = str(uuid.UUID(int=rng.getrandbits(128), version=4))
        changes.append({"op": "graph.create", "args": {"kind": kind, "id": key, "payload": payload}})
        return key

    for ty, ops in ((I, INT_OPS), (B, BOOL_OPS)):
        for op in ops:
            expr = generate(rng, ty, 4, op)
            unreachable = ["div", IMIN, -1]
            if ty == B:
                unreachable = ["eq", unreachable, 0]
            body = ["assert", ["eq", ["arg", 7], ["arg", 7]],
                    ["if", ["eq", ["arg", 0], ["arg", 0]], expr, unreachable]]
            values = [evaluate(body, row) for row in rows]
            fn = node("function", {"interface": {"params": PARAMS, "result": ty},
                                   "body": body, "effects": []})
            checks.append((fn, expr, values))
            node("test", {"suite": "property", "subject": fn, "seed": seed, "cases": 256,
                          "predicate": ["eq", ["result"], expr]})
            for index in (3, 32):
                node("contract", {"subject": fn, "contract": {
                    "requires": exact_args(rows[index]),
                    "ensures": ["eq", ["result"], values[index]], "assumptions": []}})
    return changes, rows, checks


@contextmanager
def session(cli, db, *options):
    process = subprocess.Popen([cli, "session", db, "--jobs", "4", "--solver-ms", "20000", *options],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    def call(op, **args):
        process.stdin.write(json.dumps({"op": "graph." + op, "args": args}) + "\n")
        process.stdin.flush()
        text = process.stdout.readline()
        assert text, (op, process.poll())
        reply = json.loads(text)
        assert "error" not in reply and reply.get("ok", True), reply
        return reply
    try:
        yield call
    finally:
        process.stdin.close()
        assert process.wait(timeout=20) == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("--seed", type=int, default=59131)
    opts = parser.parse_args()
    changes, rows, checks = fixture(opts.seed)
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "differential.sqlite"
        for flags in ([], ["-O2"], ["--no-cache", "-O2"]):
            with session(opts.cli, db, *flags) as call:
                if not flags:
                    handle = call("begin")["tx"]
                    staged = call("batch", tx=handle, changes=changes)
                    assert staged["staging_stats"]["verification_executions"] == len(checks)
                    report = call("commit", tx=handle)
                    assert report["stats"]["solver_checks"] == len(checks) * 4
                elif "--no-cache" not in flags:
                    report = call("verify")
                    assert report["stats"]["solver_checks"] == 0
                    assert report["stats"]["test_cases"] == 256 * len(checks)
                for subject, expr, expected in checks:
                    executed = call("execute", id=subject, inputs=rows)
                    assert executed["stats"]["jit_links"] == 1
                    assert executed["stats"]["compilation_executions"] == int("--no-cache" in flags)
                    for args, result, want in zip(rows, executed["results"], expected, strict=True):
                        assert type(result) is type(want) and result == want, (
                            opts.seed, flags, expr, args, result, want)
    print(json.dumps({"seed": opts.seed, "functions": len(checks), "vectors": len(rows),
                      "native_comparisons": len(checks) * len(rows) * 3,
                      "concrete_contracts": len(checks) * 2}))


if __name__ == "__main__":
    main()
