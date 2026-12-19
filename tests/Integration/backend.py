"""Cross-check actual native objects and enforce the resulting closure pins."""
import argparse
import json
from pathlib import Path
import tempfile

from analysis_policy import command
from flow import create
from service import Client, run
from specializations import a, b, stage
from translation import samples


def corpus():
    zero = ["literal", "f32", 0.0]
    vec = {"array": "i64", "length": 32}
    return samples() + [
        create("wide", [vec], vec, a, effects=[]),
        create("element", [vec, "i64"], "i64", ["at", a, b], effects=[]),
        create("narrow", ["i8", "i8"], "bool", ["lt", a, b], effects=[]),
        create("product", ["i8", "i8"], "i8", ["mul", a, b], effects=[]),
        create("mod", ["u16", "u16"], "u16", ["rem", a, b], effects=[]),
        create("signed", ["i32", "i32"], "i32", ["bit_or", a, b], effects=[]),
        create("quotient", ["u64"], "u64", ["div", a, ["literal", "u64", 3]], effects=[]),
        create("remainder", ["u32"], "u32", ["rem", a, ["literal", "u32", 3]], effects=[]),
        create("times", ["i64"], "i64", ["mul", a, 3], effects=[]),
        create("from_float", ["f32"], "i32", ["cast", "i32", a], effects=[]),
        create("from_int", ["i64"], "f64", ["cast", "f64", a], effects=[]),
        create("demote", ["f64"], "f32", ["cast", "f32", a], effects=[]),
        create("many", ["i64"] * 8, "i64", ["add", ["arg", 6], ["arg", 7]], effects=[]),
        create("relu", ["f32"], "f32", ["if", ["lt", a, zero], zero, a], effects=[]),
        create("affine", ["f32", "f32"], "f32",
               ["add", ["mul", a, b], ["literal", "f32", 3.0]], effects=[]),
        create("choose", ["i64", "i64"], "i64",
               ["if", ["gt", a, b], ["mul", a, b], ["add", a, b]], effects=[]),
    ]


def modules(proof):
    return {entry["id"]: entry["artifact"] for entry in proof["modules"]}


def check_conditional(mcp, db, ids, flags):
    """Distinguish bad results on each optimized x86 return path."""
    target = {"id": ids["cond"], "triple": "x86_64-pc-linux-gnu"}
    request = {"stage": "object"}
    quotient, total = ["div", a, b], ["call", ids["add"], a, b]
    with Client(mcp, db, *flags, "-O2") as client:
        call = client.call
        warm = call("validate_translation", **target, request=request)
        assert warm["status"] == "proven" and warm["stats"]["solver_checks"] == 0
        changed = stage(call, [
            create("wrong_div", ["i64", "i64"], "i64",
                   ["if", ["lt", a, b], ["add", quotient, 1], total], effects=[]),
            create("wrong_sum", ["i64", "i64"], "i64",
                   ["if", ["lt", a, b], quotient, ["add", total, 1]], effects=[]),
        ])
        for name, x, y, expected in (("wrong_div", 1, 2, 0), ("wrong_div", -20, -3, 6),
                                     ("wrong_sum", 7, 3, 10)):
            domain = ["and", ["eq", a, x], ["eq", b, y]]
            result = call("validate_translation", **target,
                          request=dict(request, candidate=changed[name], requires=domain))
            assert result["status"] == "disproven", result
            witness = result["counterexample"]
            assert witness["args"] == [x, y] and witness["source"] == {"result": expected}
            assert witness["lowered"] == {"result": expected + 1}
    with Client(mcp, db, *flags, "-O2", "--no-cache") as client:
        fresh = client.call("validate_translation", **target, request=request)
        assert fresh["status"] == "proven" and fresh["artifact"] == warm["artifact"]
        assert fresh["stats"]["solver_checks"] > 0 and not fresh["stats"]["query_reused"]


def main(tools, root):
    db, mcp, cli = root / "backend.sqlite", tools / "graph-mcp", tools / "graphc"
    flags = ["--solver-ms", "12000"]
    all_stages = {"stage": "backend"}
    machine = {"stage": "object"}
    targets = run(root, cli, "version")["targets"]
    with Client(mcp, db, *flags) as client:
        nested = create("nested", ["i64"], "i64", ["fold", 128, a, 1,
                        ["fold", 256, a, ["local", 0], ["add", ["local", 0], 1]]], effects=[])
        ids = stage(client.call, corpus() + [nested])
        call = client.call
        checked = call("validate_translation", id=ids["cond"], request=all_stages)
        assert [x["stage"] for x in checked["checks"]] == ["llvm_ir", "object"]
        assert checked["machine_code_checked"] and checked["status"] == "proven", checked
        assert checked["stats"]["jit_links"] == 0
        assert checked["stats"]["compilation_executions"] == 2
        report = call("compile", id=ids["cond"])
        assert modules(checked) == {i["id"]: i["object"] for i in report["items"]}
        warm = call("validate_translation", id=ids["cond"], request=all_stages)
        assert warm["artifact"] == checked["artifact"]
        assert warm["stats"]["solver_checks"] == warm["stats"]["query_executions"] == 0
        assert call("validate_translation", id=ids["cond"], request=machine)["stats"]["solver_checks"] == 0
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["add"], body=["sub", a, b])
        updated = call("validate_translation", tx=tx, id=ids["cond"], request=all_stages)
        assert updated["status"] == "proven" and checked["key"] != updated["key"]
        assert {k for k, v in modules(checked).items() if modules(updated)[k] != v} == {ids["add"]}
        assert updated["stats"]["compilation_executions"] == 1
        call("abort", tx=tx)
        for key in ("nested",):
            for mode in [machine, all_stages]:
                refusal = call("validate_translation", id=ids[key], request=mode)
                assert refusal["status"] == "unsupported" and not refusal["machine_code_checked"]
                if mode == all_stages:
                    assert refusal["failed_stage"] == "llvm_ir"
        for request in [{"stage": "unknown"}, {**machine, "bytes": "raw"}]:
            call("validate_translation", id=ids["add"], request=request, error=True)
        for other, expected in (("sub", "disproven"), ("commute", "proven"),
                                ("guard", "disproven"), ("fp", "incompatible")):
            proof = call("validate_translation", id=ids["add"],
                         request={**machine, "candidate": ids[other]})
            assert proof["status"] == expected, proof
            if other == "guard":
                assert proof["counterexample"]["lowered"] == {"guard": "assertion"}
            if other == "sub":
                assert proof["counterexample"]["args"] == [0, 1]
                for key, role in (("add", "source"), ("sub", "lowered")):
                    witness = proof["counterexample"]
                    result = call("execute", id=ids[key], args=witness["args"])
                    assert result["result"] == witness[role]["result"]
        restricted = call("validate_translation", id=ids["add"],
                          request={**machine, "candidate": ids["sub"], "requires": ["eq", b, 0]})
        assert restricted["status"] == "proven"
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("validate_translation", id=ids["cond"], request=all_stages)
        assert checked["artifact"] == fresh["artifact"]
        assert fresh["stats"]["solver_checks"] and not fresh["stats"]["query_reused"]
        assert fresh["stats"]["compilation_executions"] == 2
    versions = set()
    for opt in [[], ["-O2"]]:
        with Client(mcp, db, *flags, *opt) as client:
            for target in targets:
                for key in sorted(ids.keys() - {"nested"}):
                    proof = client.call("validate_translation", id=ids[key], triple=target, request=machine)
                    assert proof["stage"] == "object" and proof["status"] == "proven", (key, proof)
                    assert proof["expanded_instructions"] and proof["modeled_stack_bytes"] >= 0
                    assert proof["target"]["triple"] == target and not proof["stats"]["jit_links"]
                    if key == "cond":
                        versions.add(proof["key"])
                        actual = client.call("compile", id=ids[key], triple=target)
                        assert modules(proof) == {u["id"]: u["object"] for u in actual["items"]}
    assert len(versions) == 2 * len(targets)

    def policy(name, mode, requirements=()):
        dst = root / (name + ".json")
        rule = {"op": "graph.validate_translation", "id": ids[name], "request": mode}
        dst.write_text(json.dumps({"format": "graphc.policy/2", "require": requirements, "analyses": [rule]}))
        return ["--policy-file", dst]

    gate = policy("cond", all_stages)
    with Client(mcp, db, *flags, *gate) as client:
        call = client.call
        report = call("verify", verbose=True)
        item, = report["results"]
        assert item["machine_code_checked"] and not item["restricted_domain"]
        assert item["checked_units"] == 2 and item["evidence"] == checked["artifact"]
        assert item["object_set"] and item["stage"] == "backend"
        assert call("execute", id=ids["cond"], args=[7, 3])["result"] == 10
        assert call("execute", id=ids["many"], args=list(range(8)))["result"] == 13
        assert call("compile", id=ids["cond"], emit="wasm", error=True)["error"] == "policy"
    artifact = root / "selected"
    built = command(cli, root, "build", db, *gate, *flags, "--root", ids["cond"], "--exe", artifact)
    assert built["verified_policy"] == "custom" and artifact.is_file()
    nested = policy("add", {**machine, "requires": ["ge", a, 0]}, ["reproducible_artifact"])
    with Client(mcp, db, *flags, *nested) as client:
        report = client.call("verify", verbose=True)
        assert report["reproducible_artifacts"] == len(ids)
        item, = [v for v in report["results"] if v["kind"] == "analysis"]
        assert item["restricted_domain"] and item["checked_units"] == 1
        assert client.call("execute", id=ids["cond"], args=[3, 5])["result"] == 0
    with Client(mcp, db, "--solver-rlimit", "1", *gate) as client:
        limited = client.call("validate_translation", id=ids["cond"], request=machine)
        assert limited["status"] == "unknown" and not limited["reusable"]
        assert client.call("verify", error=True)["diagnostics"][0]["status"] == "unknown"
    unsupported = policy("nested", machine)
    with Client(mcp, db, *unsupported) as client:
        refusal = client.call("execute", id=ids["cond"], args=[0, 1], error=True)
        assert refusal["diagnostics"][0]["status"] == "unsupported"
        assert not refusal["stats"]["jit_links"]
    rejected = root / "rejected"
    report = command(cli, root, "build", db, *unsupported, "--root", ids["cond"], "--exe", rejected, status=2)
    assert not rejected.exists() and report["diagnostics"][0]["error"] == "analysis_failed"
    check_conditional(mcp, db, ids, flags)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
