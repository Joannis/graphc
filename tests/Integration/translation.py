"""Validate compiler-produced LLVM artifacts, including the actual slot bridge."""
import argparse
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client, run
from specializations import a, b, stage


def main(tools, root):
    db = root / "translation.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    s, k = ["local", 0], ["local", 1]
    add = ["add", a, b]
    choice = ["if", ["lt", a, b], ["div", a, b], ["call", "$add", a, b]]
    pair = {"record": {"flag": "bool", "x": "i64"}}
    opt = {"variant": {"empty": {}, "some": {"n": "i64"}}}
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="translation")
        ids = stage(call, [
            create("add", ["i64", "i64"], "i64", add, effects=[]),
            create("sub", ["i64", "i64"], "i64", ["sub", a, b], effects=[]),
            create("commute", ["i64", "i64"], "i64", ["add", b, a], effects=[]),
            create("cond", ["i64", "i64"], "i64", choice, effects=[]),
            create("guard", ["i64", "i64"], "i64", ["assert", ["ne", b, 0], add], effects=[]),
            create("acc", ["i64"], "i64", ["fold", 64, a, 5, ["add", s, k]], effects=[]),
            create("large", ["i64"], "i64", ["fold", 65, a, 5, ["add", s, k]], effects=[]),
            create("boolean", ["bool"], "bool", ["not", a], effects=[]),
            create("shift", ["u8", "u8"], "u8", ["shl", a, b], effects=[]),
            create("small", ["i8"], "i8", ["add", a, ["literal", "i8", 3]], effects=[]),
            create("at", [{"array": "i64", "length": 2}, "i64"], "i64", ["at", a, b], effects=[]),
            create("pack", ["i64", "bool"], pair, ["record", {"flag": b, "x": a}], effects=[]),
            create("unwrap", [opt], "i64",
                   ["match", a, {"variant": "v"}, {"empty": 0, "some": ["payload", "v", "n"]}], effects=[]),
            create("fp", ["f32", "f32"], "f32", ["mul", a, b], effects=[]),
            create("ratio", ["f64", "f64"], "f64", ["div", a, b], effects=[]),
            create("less", ["f64", "f64"], "bool", ["lt", a, b], effects=[]),
            create("echo", ["i64"], "i64", trace("X", a), effects=["output"]),
        ])

        def validate(key, **params):
            return call("validate_translation", id=ids[key], request=params)

        for key in ids.keys() - {"echo", "large"}:
            proof = validate(key)
            assert proof["status"] == "proven" and proof["stage"] == "llvm_ir", (key, proof)
            assert proof["format"] == guide["format"] and proof["expanded_instructions"] > 0
            assert not proof["machine_code_checked"] and proof["stats"]["jit_links"] == 0
        assert validate("large")["status"] == "unsupported"
        assert validate("echo")["status"] == "unsupported"
        check = validate("cond")
        assert check["stats"]["query_executions"] == 0
        assert {it["id"] for it in check["modules"]} == {ids["add"], ids["cond"]}
        assert call("explain", id=ids["cond"], query="validate_translation")["cache_status"] == "current"
        targets = run(root, tools / "graphc", "version")["targets"]
        per_target = {}
        for triple in targets:
            cross = call("validate_translation", id=ids["cond"], triple=triple)
            assert cross["target"]["triple"] == triple and cross["status"] == "proven"
            assert cross["resolutions"] == {"source": []}
            assert call("explain", id=ids["cond"], query="validate_translation",
                        triple=triple)["cache_status"] == "current"
            raw = call("compile", id=ids["cond"], triple=triple, emit="llvm_ir")
            module = next(x for x in cross["modules"] if x["id"] == ids["cond"])
            assert raw["digest"] == module["artifact"]
            assert not call("validate_translation", id=ids["cond"], triple=triple)["stats"]["solver_checks"]
            per_target[triple] = cross["artifact"]
        assert len(set(per_target.values())) == len(targets)
        assert validate("add", candidate=ids["commute"])["status"] == "proven"
        assert validate("add", candidate=ids["small"])["status"] == "incompatible"
        assert validate("add", candidate=ids["sub"], requires=["eq", b, 0])["status"] == "proven"
        assert validate("add", requires=False)["status"] == "unsupported"
        unsafe = validate("add", requires=["gt", ["div", a, b], 0])
        assert unsafe["reason"] == "undefined precondition"
        call("validate_translation", id=ids["add"], request={"llvm_ir": "no inline IR"}, error=True)
        wrong = validate("add", candidate=ids["sub"])
        assert wrong["status"] == "disproven" and wrong["reason"] == "result", wrong
        witness = wrong["counterexample"]
        assert witness["canonical"] and witness["args"] == [0, 1]
        for name, result in (("add", "source"), ("sub", "lowered")):
            actual = call("execute", id=ids[name], args=witness["args"])
            assert actual["result"] == witness[result]["result"]
        guarded = validate("add", candidate=ids["guard"])
        assert guarded["reason"] == "guard" and guarded["counterexample"]["lowered"]["guard"] == "assertion"
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["add"], body=["sub", a, b])
        updated = call("validate_translation", tx=tx, id=ids["cond"])
        assert updated["status"] == "proven" and updated["key"] != check["key"]
        # A caller imports the ABI. Its emitted IR stays intact while the proof tracks both units.
        old = {it["id"]: it["artifact"] for it in check["modules"]}
        new = {it["id"]: it["artifact"] for it in updated["modules"]}
        assert old[ids["cond"]] == new[ids["cond"]] and old[ids["add"]] != new[ids["add"]]
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("validate_translation", id=ids["cond"])
        assert fresh["artifact"] == check["artifact"]
        assert fresh["stats"]["solver_checks"] > 0 and not fresh["stats"]["query_reused"]
        for triple, artifact in per_target.items():
            assert client.call("validate_translation", id=ids["cond"], triple=triple)["artifact"] == artifact
    with Client(mcp, db, *flags, "-O2") as client:
        new = client.call("validate_translation", id=ids["cond"])
        assert new["key"] != check["key"] and new["target"]["optimization"] == 2
    with Client(mcp, db, "--solver-rlimit", "1") as client:
        limited = client.call("validate_translation", id=ids["add"], request={"candidate": ids["sub"]})
        assert limited["status"] == "unknown" and not limited["reusable"], limited


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
