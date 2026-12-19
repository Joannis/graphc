"""Verified MLIR kernel shaping, Metal worker isolation, live browser WebGPU."""
import argparse
import json
import random
import sys
import tempfile
from pathlib import Path

from browser_child import chrome, in_browser
from flow import create, trace
from service import Client
from specializations import stage

a, b = ["arg", 0], ["arg", 1]


def web(root, shader, rows):
    return in_browser(root, "const code = " + json.dumps(shader) + "; const rows = " +
                      json.dumps(rows) + """;
const adapter = await navigator.gpu?.requestAdapter();
if (!adapter) return null;
const device = await adapter.requestDevice();
device.pushErrorScope('validation');
const module = device.createShaderModule({code});
const messages = (await module.getCompilationInfo()).messages;
for (const msg of messages) if (msg.type === 'error') throw Error(msg.message);
const pipeline = await device.createComputePipelineAsync({
  layout:'auto', compute:{module, entryPoint:'graphc_map'}});
const size = rows.length * 4;
const allocate = usage => device.createBuffer({size, usage});
const buffers = [0,1].map(i => {
  const x = allocate(GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
  device.queue.writeBuffer(x, 0, Int32Array.from(rows, r => r[i]));
  return x;
});
const output = allocate(GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC);
const staging = allocate(GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ);
const group = device.createBindGroup({layout:pipeline.getBindGroupLayout(0),
  entries:[...buffers, output].map((buffer,binding)=>({binding,resource:{buffer}}))});
const encoder = device.createCommandEncoder();
const pass = encoder.beginComputePass();
pass.setPipeline(pipeline); pass.setBindGroup(0,group);
pass.dispatchWorkgroups(Math.ceil(rows.length/64)); pass.end();
encoder.copyBufferToBuffer(output,0,staging,0,size);
device.queue.submit([encoder.finish()]);
const issue = await device.popErrorScope();
if (issue) throw Error(issue.message);
await staging.mapAsync(GPUMapMode.READ);
const answer = Array.from(new Int32Array(staging.getMappedRange()));
staging.unmap(); device.destroy();
return answer;
""")


def main(tools, root, require_gpu):
    mcp, db = tools / "graph-mcp", root / "gpu.sqlite"
    with Client(mcp, db, "--timeout-ms", "15000") as client:
        call = client.call
        sample = call("describe", topic="gpu")
        pred = ["and", ["lt", a, b], ["not", ["eq", a, ["literal", "i32", -7]]]]
        branch = ["let", ["call", "$mul", a, b],
                  ["if", pred, ["add", ["local", 0], a], ["sub", ["local", 0], b]]]
        u = ["if", ["gt", a, b], ["bit_xor", a, b], ["bit_or", a, b]]
        f = ["if", ["le", a, b], ["mul", a, ["literal", "f32", 1.5]], ["add", a, b]]
        ids = stage(call, [
            create("mul", ["i32"] * 2, "i32", sample["payload"]["body"], effects=[]),
            create("branch", ["i32"] * 2, "i32", branch, effects=[]),
            create("unsigned", ["u32"] * 2, "u32", u, effects=[]),
            create("float", ["f32"] * 2, "f32", f, effects=[]),
            create("fallible", ["i32"] * 2, "i32", ["div", a, b], effects=[]),
            create("wide", ["f64"], "f64", a, effects=[]),
            create("io", ["i32"], "i32", trace("X", a), effects=["output"]),
            create("recursive", ["i32"], "i32", ["call", "$recursive", a], effects=[]),
        ])
        rng = random.Random(170)
        rows = [[-7, 4], [2**31 - 1, -3], [-2**31, 2], [0, 0]]
        rows += [[rng.randrange(-2**31, 2**31) for _ in range(2)] for _ in range(253-len(rows))]
        samples = {"branch": rows, "mul": sample["inputs"],
                   "unsigned": [[2**32-1, 42], [4, 2**31+2], [2, 1]],
                   "float": [[0.0, 4.0], [1.5, 3.25], [2.0, -4.25], [-3.0, 1.0]]}
        ir = call("compile", id=ids["branch"], emit="gpu_mlir")["ir"]
        assert ids["branch"] in ir and all(token in ir for token in
               ["gpu.func", "gpu.global_id", "arith.muli", "arith.cmpi slt", "memref.store"])
        shader = call("compile", id=ids["branch"], emit="wgsl")
        assert "global_invocation_id" in shader["ir"] and "bitcast<i32>" in shader["ir"]
        obtained = set()
        for name, inputs in samples.items():
            scalar = ids[name]
            expected = call("execute", id=scalar, inputs=inputs, device="cpu")["results"]
            code = call("compile", id=scalar, emit="metal")
            assert "kernel void graphc_map" in code["ir"] and code["target"] == "metal"
            if name == "branch" and chrome():
                received = web(root, shader["ir"], rows)
                if received is not None:
                    assert received == expected
                    obtained.add("wgsl")
                    print("WebGPU", len(received), "matching rows")
            if sys.platform == "darwin":
                device = "metal_checked" if name in ("branch", "unsigned") else "metal"
                result = call("execute", id=scalar, inputs=inputs, device=device)
                report = result["accelerator"]
                assert result["results"] == expected, result
                assert report["cpu_compared"] == (name != "mul")
                assert report["threads"] == len(inputs) and report["kernel"] == code["digest"]
                print(report["device"], name, report["threads"], "matching rows")
                obtained.add("metal")
            else:
                result = call("execute", id=scalar, inputs=inputs, device="metal", error=True)
                assert result["error"] == "device_unavailable", result
        if require_gpu:
            assert obtained == {"metal", "wgsl"}, obtained
        for name in ("fallible", "wide", "io", "recursive"):
            for emit in ("gpu_mlir", "wgsl", "metal"):
                error = call("compile", id=ids[name], emit=emit, error=True)
                assert error["error"] == "accelerator", (name, error)
        for option in (dict(device="metal", input="x"), dict(device="missing"), dict(device="metal", live=True)):
            call("execute", id=ids["mul"], args=[1, 2], error=True, **option)
        call("execute", id=ids["mul"], args=[2**31, 0], device="metal", error=True)
        assert call("explain", id=ids["branch"], query="wgsl")["cache_status"] == "current"
        warm = call("compile", id=ids["branch"], emit="wgsl")
        assert warm["stats"]["query_executions"] == 0
        tx = call("begin")["tx"]
        call("mutate", id=ids["mul"], tx=tx, body=["add", a, b])
        updated = call("compile", id=ids["branch"], emit="wgsl", tx=tx)
        assert updated["digest"] != warm["digest"] and updated["stats"]["compilation_executions"]
        call("abort", tx=tx)
    with Client(mcp, db, "--no-cache") as client:
        fresh = client.call("compile", id=ids["branch"], emit="wgsl")
        assert fresh["ir"] == warm["ir"] and fresh["digest"] == warm["digest"]
        assert fresh["stats"]["query_reused"] == 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--require-gpu", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.require_gpu)
