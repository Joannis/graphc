"""Source proofs for each device boundary and exact policy-bound publication."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

from analysis_policy import command
from flow import a, b, create
from service import Client
from specializations import stage
from tensor import arg, binary, step, tensor


def corpus():
    coords = {"array": "i32", "length": 2}
    packet = {"record": {"p": coords, "x": "i32"}}
    p, x = ["field", a, "p"], ["field", a, "x"]
    changed = ["map", ["lambda", ["k"], ["mul", ["ref", "k"], x]], p]
    wide = {"array": "u32", "length": 64}
    limb = ["if", ["gt", a, b], ["bit_xor", a, b], ["bit_and", a, b]]
    guard = ["and", ["lt", a, b], ["not", ["eq", a, ["literal", "i32", -7]]]]
    branch = ["let", ["call", "$times", a, b],
              ["if", guard, ["add", ["local", 0], a], ["sub", ["local", 0], b]]]
    fp = ["add", ["mul", a, b], ["literal", "f32", 1.5]]
    return [
        binary("plus", "add"), binary("minus", "sub"), binary("times", "mul"),
        binary("fallible", "div"),
        create("branch", ["i32", "i32"], "i32", branch, effects=[]),
        create("bits", ["u32", "u32"], "u32", limb, effects=[]),
        create("wide", [wide], wide, a, effects=[]),
        create("fp", ["f32", "f32"], "f32", fp, effects=[]),
        create("packet", [packet, "i32"], packet,
               ["if", ["lt", x, b], ["with", a, "p", changed],
                ["literal", packet, {"p": [2, -3], "x": 4}]], effects=[]),
        tensor("two", [("i32", [4])], [step("map", 0, 0, kernel="$plus"),
                                       step("map", 1, 0, kernel="$times")], [2]),
    ]


def main(tools, root, browser, require_gpu):
    mcp, cli, db = tools / "graph-mcp", tools / "graphc", root / "devices.sqlite"
    flags = ["--solver-ms", "12000", "--timeout-ms", "15000"]
    raw = ["gpu_mlir", "metal", "wgsl"]
    guarded = ["metal_checked"] + (["webgpu"] if browser else [])
    proofs = {}
    with Client(mcp, db, *flags, "--allow-spec-changes") as session:
        call = session.call
        assert set(raw + guarded) <= set(call("describe", topic="translation")["stages"])
        ids = stage(call, corpus())
        for part in raw + guarded:
            request = {"stage": part}
            result = call("validate_translation", id=ids["branch"], request=request)
            assert result["status"] == "proven" and result["gpu_mlir_checked"], result
            assert not result["device_binary_checked"] and result["stats"]["jit_links"] == 0
            assert result["gpu_mlir"] == call("compile", id=ids["branch"], emit="gpu_mlir")["digest"]
            if part != "gpu_mlir":
                shader = call("compile", id=ids["branch"], emit=result["shader_format"])
                assert result["kernel"] == shader["digest"]
            if part in guarded:
                expected = "backend" if part == "metal_checked" else "wasm"
                proof = call("validate_translation", id=ids["branch"], request={"stage": expected})
                assert result["reference"]["artifact"] == proof["artifact"]
            proofs[part] = result
            warm = call("validate_translation", id=ids["branch"], request=request)
            assert warm["artifact"] == result["artifact"]
            assert warm["stats"]["query_executions"] == warm["stats"]["solver_checks"] == 0
            assert not warm["stats"].get("validation_links")
            assert call("validate_translation", id=ids["times"], request=request,
                        triple="aarch64-unknown-linux-gnu", error=True)["error"] == "target"
            wrong = call("validate_translation", id=ids["plus"],
                         request={**request, "candidate": ids["minus"]})
            assert wrong["status"] == "disproven"
            assert wrong["failed_stage"] == ("reference" if part in guarded else "gpu_mlir")
            assert wrong.get("reference", wrong)["counterexample"]["args"] == [0, 1]
            restricted = call("validate_translation", id=ids["plus"],
                              request={**request, "candidate": ids["minus"],
                                       "requires": ["eq", b, ["literal", "i32", 0]]})
            assert restricted["status"] == "proven"
            for key in ["bits", "packet", "wide"]:
                sample = call("validate_translation", id=ids[key], request=request)
                assert sample["status"] == "proven", (key, part, sample)
            pending = call("validate_translation", id=ids["fallible"], request=request)
            assert pending["status"] == "unsupported" and "div" in pending["reason"]
        # Guard failure needs an independent reference. The raw GPU operation
        # can overflow even with finite GraphC arguments.
        for part in guarded + ["wgsl"]:
            result = call("validate_translation", id=ids["fp"], request={"stage": part})
            if part in guarded:
                assert result["status"] == "proven", result
                assert "RNE" in result["numeric_semantics"]
            else:
                assert result["status"] == "disproven" and result["reason"] == "guard"
                assert result["counterexample"]["source"] == {"guard": "numeric"}
        tx = call("begin")["tx"]
        call("mutate", id=ids["times"], tx=tx, body=["sub", a, b])
        for part in guarded:
            result = call("validate_translation", id=ids["branch"], request={"stage": part}, tx=tx)
            old = proofs[part]
            assert result["status"] == "proven" and result["key"] != old["key"]
            assert result["kernel"] != old["kernel"] and result["gpu_mlir"] != old["gpu_mlir"]
            assert result["reference"]["artifact"] != old["reference"]["artifact"]
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as session:
        for part in guarded:
            result = session.call("validate_translation", id=ids["branch"], request={"stage": part})
            assert result["artifact"] == proofs[part]["artifact"]
            assert result["stats"]["solver_checks"] > 0 and not result["stats"]["query_reused"]

    def policy(part, *keys):
        path = root / (part + ".json")
        rules = [{"op": "graph.validate_translation", "id": ids[key], "request": {"stage": part}}
                 for key in keys]
        path.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": rules}))
        return ["--policy-file", path]

    for part in raw:
        with Client(mcp, db, *flags, *policy(part, "branch")) as session:
            call = session.call
            result = call("compile", id=ids["branch"], emit=part)
            assert result["digest"] == proofs[part].get("kernel", proofs[part]["gpu_mlir"])
            assert call("compile", id=ids["times"], emit=part, error=True)["error"] == "policy"
            assert call("execute", id=ids["branch"], args=[2, 1], error=True)["error"] == "policy"
            if browser:
                bad = call("compile", id=ids["branch"], emit="webgpu", error=True)
                assert bad["error"] == "policy"
    gate = policy("metal_checked", "branch", "times", "plus")
    with Client(mcp, db, *flags, *gate) as session:
        call = session.call
        item = next(x for x in call("verify", verbose=True)["results"] if x["subject"] == ids["branch"])
        assert item["machine_code_checked"] and not item["device_binary_checked"]
        assert item["checked_units"] == 2 and item["kernel"] == proofs["metal_checked"]["kernel"]
        assert item["reference"] == proofs["metal_checked"]["reference"]["artifact"]
        assert call("compile", id=ids["branch"], emit="metal", error=True)["error"] == "policy"
        assert call("execute", id=ids["minus"], args=[1, 0], device="metal",
                    error=True)["error"] == "policy"
        if sys.platform == "darwin":
            result = call("execute", id=ids["branch"], args=[6, 2], device="metal")
            assert result["result"] == 10 and result["accelerator"]["cpu_compared"]
            assert result["accelerator"]["kernel"] == item["kernel"]
            actual = call("execute", id=ids["two"], args=[arg([4], 1, 2, 3, 4)], device="metal_checked")
            assert actual["results"][0]["values"] == [2, 8, 18, 32]
        else:
            assert not require_gpu

    if browser:
        gate = policy("webgpu", "branch", "times", "plus")
        with Client(mcp, db, *flags, *gate) as session:
            call = session.call
            result = call("compile", id=ids["branch"], emit="webgpu")
            assert result["manifest"]["kernel"] == proofs["webgpu"]["kernel"]
            assert call("compile", id=ids["branch"], emit="wgsl", error=True)["error"] == "policy"
            assert call("compile", id=ids["minus"], emit="webgpu", error=True)["error"] == "policy"
            assert call("execute", id=ids["branch"], args=[2, 3], error=True)["error"] == "policy"
            two = call("compile", id=ids["two"], emit="webgpu")
            assert two["manifest"]["kernels"] == 2
        out = root / "published"
        built = command(cli, root, "build", db, "--root", ids["two"], *flags, *gate, "--webgpu", out)
        assert built["artifact"] == two["manifest"]["bundle"] and (out / "kernels.bin").is_file()
        with Client(mcp, db, *flags, *policy("webgpu", "plus")) as session:
            refused = session.call("compile", id=ids["two"], emit="webgpu", error=True)
            assert refused["error"] == "policy" and refused["node"] == ids["times"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--browser", action="store_true")
    parser.add_argument("--require-gpu", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.browser, options.require_gpu)
