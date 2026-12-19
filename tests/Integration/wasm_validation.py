"""Validate linked bytes, including entry frames, guards and pinned browser publication."""
import argparse
import base64
import json
from pathlib import Path
import tempfile

from analysis_policy import command
from backend import corpus, modules
from backend_matrix import cases
from service import Client
from specializations import a, b, stage
from tensor import binary, step, tensor


def main(tools, root):
    db, cli, mcp = root / "linked.sqlite", tools / "graphc", tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    wasm = {"stage": "wasm"}

    def policy(name, *subjects, require=()):
        path = root / (name + ".json")
        rules = [{"op": "graph.validate_translation", "id": node, "request": wasm}
                 for node in subjects]
        path.write_text(json.dumps({"format": "graphc.policy/2", "require": require,
                                    "analyses": rules}))
        return ["--policy-file", path]

    with Client(mcp, db, *flags, "--allow-spec-changes") as client:
        call = client.call
        assert "wasm" in call("describe", topic="translation")["stages"]
        ids = stage(call, corpus())
        selection = ids["cond"]
        cold = call("validate_translation", id=selection, request=wasm, verbose=True)
        assert cold["status"] == "proven" and cold["linked_module_checked"], cold
        assert cold["target"]["triple"] == "wasm32-unknown-unknown"
        assert not cold["machine_code_checked"] and cold["stats"]["jit_links"] == 0
        assert cold["stats"]["validation_links"] == 1
        assert cold["stats"]["compilation_executions"] == 3
        assert call("explain", id=selection, query="wasm_link")["cache_status"] == "current"
        compiled = call("compile", id=selection, emit="wasm")
        manifest = compiled["manifest"]
        assert compiled["link_executions"] == 1
        assert cold["bridge"] == manifest["bridge"]
        assert modules(cold) == {node: unit["digest"] for node, unit in manifest["objects"].items()}
        assert cold["module_bytes"] == len(base64.b64decode(compiled["module"]))
        warm = call("validate_translation", id=selection, request=wasm)
        assert warm["artifact"] == cold["artifact"]
        assert warm["stats"]["solver_checks"] == warm["stats"]["query_executions"] == 0
        assert not warm["stats"].get("validation_links")
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["add"], body=["sub", a, b])
        updated = call("validate_translation", tx=tx, id=selection, request=wasm)
        assert updated["status"] == "proven" and updated["key"] != cold["key"]
        assert updated["stats"]["validation_links"] == 1
        assert updated["stats"]["compilation_executions"] == 1
        assert updated["linked_module"] != cold["linked_module"] and updated["bridge"] == cold["bridge"]
        assert modules(updated)[selection] == modules(cold)[selection]
        assert modules(updated)[ids["add"]] != modules(cold)[ids["add"]]
        call("abort", tx=tx)
        for key in ["echo", "large"]:
            pending = call("validate_translation", id=ids[key], request=wasm)
            assert pending["status"] == "unsupported" and not pending["linked_module_checked"]
            assert not pending["stats"].get("validation_links")
        wrong = call("validate_translation", id=ids["add"],
                     request={**wasm, "candidate": ids["sub"]})
        assert wrong["status"] == "disproven" and wrong["counterexample"]["args"] == [0, 1]
        assert wrong["counterexample"]["lowered"] == {"result": -1}
        restricted = call("validate_translation", id=ids["add"],
                          request={**wasm, "candidate": ids["sub"], "requires": ["eq", b, 0]})
        assert restricted["status"] == "proven"
        guarded = call("validate_translation", id=ids["add"], request={**wasm, "candidate": ids["guard"]})
        assert guarded["reason"] == "guard" and guarded["counterexample"]["lowered"]["guard"] == "assertion"
        assert call("validate_translation", id=selection, triple="aarch64-unknown-linux-gnu",
                    request=wasm, error=True)["error"] == "target"
        matrix = list(cases())
        for i in range(0, len(matrix), 30):
            ids.update(stage(call, matrix[i:i+30]))
        refs = stage(call, [binary("plus", "add"), binary("times", "mul"),
                            tensor("two", [("i32", [4])], [step("map", 0, 0, kernel="$plus"),
                                                           step("map", 1, 0, kernel="$times")], [2])])
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("validate_translation", id=selection, request=wasm)
        assert fresh["artifact"] == cold["artifact"] and fresh["stats"]["solver_checks"] > 0
        assert fresh["stats"]["validation_links"] == 1 and not fresh["stats"]["query_reused"]
    for options in ([], ["-O2"]):
        with Client(mcp, db, *flags, *options) as client:
            for name in sorted(ids.keys() - {"echo", "large"}):
                result = client.call("validate_translation", id=ids[name], request=wasm)
                assert result["status"] == "proven" and result["expanded_instructions"], (name, result)
                if name == "cond":
                    assert (cold["linked_module"] != result["linked_module"]) == bool(options)
    gate = policy("wasm", selection)
    with Client(mcp, db, *flags, *gate) as client:
        call = client.call
        verification = call("verify", verbose=True)
        item, = verification["results"]
        assert item["linked_module"] == cold["linked_module"] and item["checked_units"] == 2
        assert item["evidence"] == cold["artifact"] and item["linked_module_checked"]
        assert call("compile", id=selection, emit="wasm")["module"] == compiled["module"]
        assert call("compile", id=ids["add"], emit="wasm", error=True)["error"] == "policy"
        assert call("compile", id=selection, emit="webgpu", error=True)["error"] == "policy"
        assert call("execute", id=selection, args=[3, 5], error=True)["error"] == "policy"
    out = root / "browser"
    published = command(cli, root, "build", db, "--root", selection, *flags, *gate, "--wasm", out)
    assert published["verified_policy"] == "custom"
    assert (out / "app.wasm").read_bytes() == base64.b64decode(compiled["module"])
    for args in [["--root", ids["sub"], "--wasm"], ["--root", selection, "--exe"]]:
        failed = command(cli, root, "build", db, *gate, *args, root / "denied", status=1)
        assert failed["error"] == "policy" and not (root / "denied").exists()
    for count, keys in enumerate([["plus"], ["plus", "times"]]):
        with Client(mcp, db, *flags, *policy("kernels", *(refs[k] for k in keys))) as client:
            bundle = client.call("compile", id=refs["two"], emit="wasm", error=not count)
            if count:
                assert bundle["manifest"]["kernels"] == 2
            else:
                assert bundle["error"] == "policy" and bundle["node"] == refs["times"]

    # Exercise the checked source application entry and independent locked link.
    app = root / "app"
    app.mkdir()
    with Client(mcp, None, "--project", app, "--allow-spec-changes") as client:
        client.call("app_init", template="command", checked=True)
        entry = client.call("app_obligations")["entry"]
    app_gate = policy("application", entry)
    with Client(mcp, None, "--project", app, "--allow-spec-changes", *app_gate) as client:
        call = client.call
        assert call("app_obligations")["analysis_checks"] == 1
        assert call("app_test")["analysis_checks"] == 1
        review = call("app_preview", wasm=True)
        built = call("app_build", wasm=True, if_review=review["review"])
        assert built["ok"] and built["analysis_checks"] == 1
    locked = command(cli, app, "build", "--locked", "--wasm", *app_gate)
    assert locked["artifact"] == built["artifact"] and locked["analysis_checks"] == 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
