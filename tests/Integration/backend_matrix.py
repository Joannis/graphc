"""Exercise native operand widths, ABI lowering and target-specific optimizations."""
import argparse
from pathlib import Path
import tempfile

from flow import create
from service import Client, run
from specializations import a, b, stage


def cases():
    for t in ("i8", "u16", "i32", "u32", "i64", "u64"):
        for op in ("add", "sub", "mul", "div", "rem", "shl", "lshr", "ashr",
                   "bit_and", "bit_or", "bit_xor", "eq", "lt", "le"):
            result = "bool" if op in ("eq", "lt", "le") else t
            yield create(t + op, [t, t], result, [op, a, b], effects=[])
        for op in ("add", "mul", "div", "rem"):
            yield create(t + op + "const", [t], t, [op, a, ["literal", t, 3]], effects=[])
    for t in ("f32", "f64"):
        for op in ("add", "mul", "div", "sub", "eq", "ne", "lt", "le", "ge", "gt"):
            result = t if op in ("add", "mul", "div", "sub") else "bool"
            yield create(t + op, [t, t], result, [op, a, b], effects=[])
    for t, types in {"i64": ["u8", "i32", "u64", "f32", "f64"],
                     "i32": ["u32", "i64", "f32", "f64"], "u8": ["u64", "i32", "i8", "f32"],
                     "f32": ["i32", "u32", "f64"], "f64": ["i64", "f32"]}.items():
        for u in types:
            yield create(t + "to" + u, [t], u, ["cast", u, a], effects=[])
    for n in (3, 5, 8, 32):
        vec = {"array": "i64", "length": n}
        last = ["at", a, n-1]
        yield create("vec" + str(n), [vec], "i64", last, effects=[])
        yield create("vecd" + str(n), [vec, "i64"], "i64", ["at", a, b], effects=[])
        yield create("vecp" + str(n), [vec], "i64", ["add", ["at", a, 0], last], effects=[])
        yield create("vecr" + str(n), [vec], vec, a, effects=[])
    for n in (1, 2, 3, 7, 8, 16, 31, 64):
        for op in ("mul", "div"):
            yield create(op + str(n), ["i64"], "i64", [op, a, n], effects=[])


def check_conversion(tools, db, original):
    """The conversion shortcut must preserve guards and recheck concrete disagreements."""
    flags = ["--solver-ms", "12000"]
    request = {"stage": "object"}
    with Client(tools / "graph-mcp", db, *flags) as agent:
        call = agent.call
        cast = ["cast", "i64", a]
        candidates = stage(call, [
            create("offset", ["f64"], "i64", ["add", cast, 1], effects=[]),
            create("narrow", ["f64"], "i64", ["cast", "i64", ["cast", "i32", a]], effects=[]),
        ])
        warm = call("validate_translation", id=original, request=request)
        assert warm["status"] == "proven" and warm["stats"]["solver_checks"] == 0
        for key, x, expected in (("offset", 7.75, {"result": 8}),
                                 ("narrow", 2147483648.0, {"guard": "numeric"})):
            changed = dict(request, candidate=candidates[key], requires=["eq", a, ["literal", "f64", x]])
            proof = call("validate_translation", id=original, request=changed)
            assert proof["status"] == "disproven", proof
            example = proof["counterexample"]
            assert example["args"] == [x] and example["source"] == {"result": int(x)}
            assert example["lowered"] == expected
    with Client(tools / "graph-mcp", db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=original, request=request)
        assert fresh["status"] == "proven" and fresh["artifact"] == warm["artifact"]
        assert fresh["stats"]["solver_checks"] > 0 and not fresh["stats"]["query_reused"]


def main(tools, root):
    db, mcp = root / "matrix.sqlite", tools / "graph-mcp"
    triples = run(root, tools / "graphc", "version")["targets"]
    ids, subjects = {}, list(cases())
    with Client(mcp, db) as agent:
        for i in range(0, len(subjects), 30):
            ids.update(stage(agent.call, subjects[i:i+30]))
    assert len(subjects) == len(ids)
    for flags in ([], ["-O2"]):
        with Client(mcp, db, "--solver-ms", "12000", *flags) as agent:
            for triple in triples:
                for key, subject in ids.items():
                    proof = agent.call("validate_translation", id=subject, triple=triple,
                                       request={"stage": "object"})
                    assert proof["machine_code_checked"] and proof["status"] == "proven", (
                        flags, triple, key, proof)
                    assert proof["stats"]["jit_links"] == 0
    check_conversion(tools, db, ids["f64toi64"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
