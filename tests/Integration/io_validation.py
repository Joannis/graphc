"""Prove GraphC byte operations through IR and the exact native object closure."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import a, create, trace
from service import Client, run
from specializations import stage


def observed(page):
    assert "next" not in page
    data = page["data"]
    return data.encode() if isinstance(data, str) else bytes.fromhex(data["hex"])


def samples():
    inp, out, io = ["input"], ["output"], ["input", "output"]
    params = ["i64"]
    return [
        create("length", [], "i64", ["input_length"], effects=inp),
        create("read", params, "i64", ["byte", a], effects=inp),
        create("other", params, "i64", ["byte", ["add", a, 1]], effects=inp),
        create("emit", params, "i64", ["emit", a], effects=out),
        create("abc", params, "i64", trace("ABC", a), effects=out),
        create("ab", params, "i64", trace("AB", a), effects=out),
        create("abc2", params, "i64", trace("A", trace("BC", a)), effects=out),
        create("wrong", params, "i64", trace("ADC", a), effects=out),
        create("bytes", params, "i64", trace("Hello, GraphC!\0 🪴", a), effects=out),
        create("large", params, "i64", trace("XY Z" * 60, a), effects=out),
        create("single", params, "i64", ["emit", ["byte", a]], effects=io),
        create("double", params, "i64", ["let", ["emit", ["byte", a]], ["emit", ["byte", 0]]], effects=io),
        create("join", params, "i64", ["if", ["gt", a, 1], ["emit", ["byte", 0]], ["emit", a]], effects=io),
        create("calls", params, "i64", ["call", "$emit", ["call", "$read", a]], effects=io),
        create("copy", [], "i64", ["fold", 8, ["input_length"], 0, ["emit", ["byte", ["local",1]]]], effects=io),
    ]


def main(tools, root):
    db = root / "io.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    targets = run(root, tools / "graphc", "version")["targets"]
    with Client(mcp, db, *flags) as agent:
        ids = stage(agent.call, samples())
    for optimization in [[], ["-O2"]]:
        with Client(mcp, db, *flags, *optimization) as agent:
            for triple in targets:
                def check(key, part="backend", candidate=None, **extra):
                    request = {"stage": part, **extra}
                    if candidate:
                        request["candidate"] = ids[candidate]
                    return agent.call("validate_translation", id=ids[key], triple=triple,
                                      request=request)

                for key in ids:
                    q = check(key)
                    assert q["status"] == "proven", (key, q)
                    assert q["effects"] and q["machine_code_checked"] and not q["stats"]["jit_links"]
                    assert [s["status"] for s in q["checks"]] == ["proven", "proven"]
                assert check("ab", candidate="abc")["reason"] == "output_length"
                assert check("abc", candidate="abc2")["status"] == "proven"
                assert check("single", candidate="calls")["status"] == "proven"
                for part in ["llvm_ir", "object"]:
                    different = check("abc", part, "wrong")
                    assert different["status"] == "disproven" and different["reason"] == "output_byte"
                    witness = different["counterexample"]
                    assert witness["offset"] == 1 and witness["source_output_length"] == 3
                    assert witness["source_byte"] == 66 and witness["lowered_byte"] == 68
                    bad = check("read", part, "other")
                    assert bad["status"] == "disproven" and "input_length" in bad["counterexample"]
                    assert bad["reason"] == "guard"
                    assert bad["counterexample"]["canonical"] and bad["counterexample"]["input_length"] == 1
                assert check("calls", requires=["lt", a, ["input_length"]])["status"] == "proven"
                assert check("calls", requires=["lt", ["input_length"], 0])["status"] == "unsupported"

    mode = {"stage": "backend"}
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        first = call("validate_translation", id=ids["calls"], request=mode)
        assert not first["stats"]["query_executions"]
        tx = call("begin")["tx"]
        call("mutate", id=ids["emit"], tx=tx, body=["emit", ["bit_xor", a, 1]])
        updated = call("validate_translation", id=ids["calls"], request=mode, tx=tx)
        assert updated["status"] == "proven" and updated["artifact"] != first["artifact"]
        assert updated["stats"]["compilation_executions"] == 1
        call("commit", tx=tx)
        warm = call("validate_translation", id=ids["calls"], request=mode)
        assert not warm["stats"]["query_executions"] and not warm["stats"]["solver_checks"]
        assert warm["artifact"] == updated["artifact"]

    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=ids["calls"], request=mode)
        assert fresh["artifact"] == warm["artifact"]
        assert fresh["stats"]["solver_checks"] and not fresh["stats"]["query_reused"]

    rules = [{"op": "graph.validate_translation", "id": ids[name], "request": mode}
             for name in ("copy", "calls", "bytes")]
    policy = root / "policy.json"
    policy.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": rules}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        q = call("verify", verbose=True)
        assert len(q["results"]) == 3
        assert all(r["machine_code_checked"] and not r["restricted_domain"] for r in q["results"])
        data = {"hex": "01ff00"}
        copy = call("execute", id=ids["copy"], input=data, args=[])
        assert observed(copy["output"]) == bytes.fromhex(data["hex"])
        assert copy["result"] == 0 and copy["stats"]["jit_links"] == 1
        changed = call("execute", id=ids["calls"], input=data, args=[0])
        assert observed(changed["output"]) == bytes([0])
        failed = call("execute", id=ids["calls"], input=data, args=[3], error=True)
        assert failed["error"] == "bounds" and "output" not in failed
        text = call("execute", id=ids["bytes"], args=[7])
        assert observed(text["output"]) == "Hello, GraphC!\0 🪴".encode()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
