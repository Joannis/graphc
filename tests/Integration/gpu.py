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


def flatten(x):
    if isinstance(x, (int, float)):
        return [x]
    items = x if isinstance(x, list) else [x[k] for k in sorted(x)]
    return [v for item in items for v in flatten(item)]


def web(root, shader, rows):
    layout = shader["layout"]
    columns = [flatten(list(column)) for column in zip(*rows)]
    params = {"code": shader["ir"], "rows": len(rows), "columns": columns, "layout": layout}
    return in_browser(root, "const {code, rows, columns, layout} = " + json.dumps(params) + """;
const adapter = await navigator.gpu?.requestAdapter();
if (!adapter) return null;
const device = await adapter.requestDevice();
device.pushErrorScope('validation');
const module = device.createShaderModule({code});
const messages = (await module.getCompilationInfo()).messages;
for (const msg of messages) if (msg.type === 'error') throw Error(msg.message);
const pipeline = await device.createComputePipelineAsync({
  layout:'auto', compute:{module, entryPoint:'graphc_map'}});
const size = rows * layout.output_words * 4;
const allocate = (usage,n=size) => device.createBuffer({size:n, usage});
const words = {i32:Int32Array, u32:Uint32Array, f32:Float32Array}[layout.scalar];
const buffers = columns.map((data,i) => {
  if (data.length !== rows * layout.input_words[i]) throw Error("invalid product stride");
  const x = allocate(GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST,data.length * 4);
  device.queue.writeBuffer(x, 0, words.from(data));
  return x;
});
const output = allocate(GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC);
const staging = allocate(GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ);
const group = device.createBindGroup({layout:pipeline.getBindGroupLayout(0),
  entries:[...buffers, output].map((buffer,binding)=>({binding,resource:{buffer}}))});
const encoder = device.createCommandEncoder();
const pass = encoder.beginComputePass();
pass.setPipeline(pipeline); pass.setBindGroup(0,group);
pass.dispatchWorkgroups(Math.ceil(rows/64)); pass.end();
encoder.copyBufferToBuffer(output,0,staging,0,size);
device.queue.submit([encoder.finish()]);
const issue = await device.popErrorScope();
if (issue) throw Error(issue.message);
await staging.mapAsync(GPUMapMode.READ);
const answer = Array.from(new words(staging.getMappedRange()));
staging.unmap(); device.destroy();
return answer;
""")


def main(tools, root, require_gpu):
    mcp, db = tools / "graph-mcp", root / "gpu.sqlite"
    with Client(mcp, db, "--timeout-ms", "15000", "--allow-spec-changes") as client:
        call = client.call
        sample = call("describe", topic="gpu")
        pred = ["and", ["lt", a, b], ["not", ["eq", a, ["literal", "i32", -7]]]]
        branch = ["let", ["call", "$mul", a, b],
                  ["if", pred, ["add", ["local", 0], a], ["sub", ["local", 0], b]]]
        u = ["if", ["gt", a, b], ["bit_xor", a, b], ["bit_or", a, b]]
        f = ["if", ["le", a, b], ["mul", a, ["literal", "f32", 1.5]], ["add", a, b]]
        vec = {"array": "f32", "length": 3}
        coords = {"array": "i32", "length": 2}
        packet = {"record": {"p": coords, "x": "i32"}}
        array64 = {"array": "u32", "length": 64}
        gradient = ["fold", 3, 3, ["literal", "f32", 0.0], ["add", ["local", 0],
                    ["mul", ["at", a, ["local", 1]], ["at", b, ["local", 1]]]]]
        loss = ["let", ["sub", ["call", "$dot", a, b], ["arg", 2]],
                ["mul", ["local", 0], ["local", 0]]]
        pair = ["field", a, "p"]
        offset = ["field", a, "x"]
        transform = ["map", ["lambda", ["x"], ["mul", ["ref", "x"], offset]], pair]
        mixed = ["if", ["lt", offset, b], ["with", a, "p", transform],
                 ["literal", packet, {"p": [2, -3], "x": 4}]]
        ids = stage(call, [
            create("mul", ["i32"] * 2, "i32", sample["payload"]["body"], effects=[]),
            create("branch", ["i32"] * 2, "i32", branch, effects=[]),
            create("unsigned", ["u32"] * 2, "u32", u, effects=[]),
            create("float", ["f32"] * 2, "f32", f, effects=[]),
            create("fallible", ["i32"] * 2, "i32", ["div", a, b], effects=[]),
            create("wide", ["f64"], "f64", a, effects=[]),
            create("io", ["i32"], "i32", trace("X", a), effects=["output"]),
            create("recursive", ["i32"], "i32", ["call", "$recursive", a], effects=[]),
            create("dot", [vec, vec], "f32", gradient, effects=[]),
            create("loss", [vec, vec, "f32"], "f32", loss, effects=[]),
            create("packet", [packet, "i32"], packet, ["block", ["return", mixed]]),
            create("identity", [array64], array64, a, effects=[]),
            create("wrong", [coords], "i32", ["at", a, 2], effects=[]),
            create("wrongCount", ["u32"], "u32", ["fold", 65, 65, a, ["local", 0]], effects=[]),
            create("mixed", [coords], "u32", ["literal", "u32", 0], effects=[]),
        ])
        derivation = call("differentiate", id=ids["loss"], request={"mode": "reverse"})
        stage(call, derivation["changes"])
        ids["gradient"] = derivation["entry"]
        rng = random.Random(170)
        rows = [[-7, 4], [2**31 - 1, -3], [-2**31, 2], [0, 0]]
        rows += [[rng.randrange(-2**31, 2**31) for _ in range(2)] for _ in range(253-len(rows))]
        features = [[[rng.randint(-8, 8) / 4.0 for _ in range(3)],
                     [0.25, 0.5, 1.0], rng.randint(-4, 4) * 1.0] for _ in range(137)]
        packets = [[{"x": -2, "p": [-2**31, 7]}, 2], [{"x": 4, "p": [1, 2]}, 3]]
        samples = {"branch": rows, "mul": sample["inputs"], "packet": packets,
                   "gradient": features, "identity": [[[k+j for k in range(64)]] for j in range(256)],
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
            layout = code["layout"]
            assert layout["format"] == "graphc.kernel/2"
            assert layout["input_words"] == [len(flatten(i)) for i in inputs[0]]
            assert layout["output_words"] == len(flatten(expected[0]))
            assert layout["requires_cpu_check"] == (name in ("float", "gradient"))
            if name == "gradient":
                assert layout["input_words"] == [3, 3, 1] and layout["output_words"] == 8
                for (x, weights, target), got in zip(inputs, expected):
                    error = sum(i * j for i, j in zip(x, weights)) - target
                    assert got == {"d0": [2*error*w for w in weights], "d1": [2*error*z for z in x],
                                   "d2": -2*error, "value": error*error}
            if name in ("branch", "gradient", "packet") and chrome():
                shader = call("compile", id=scalar, emit="wgsl")
                assert shader["layout"] == layout
                received = web(root, shader, inputs)
                if received is not None:
                    assert received == flatten(expected)
                    obtained.add(name)
                    print("WebGPU", name, len(inputs), "matching rows")
            if sys.platform == "darwin":
                device = "metal_checked" if name in ("branch", "unsigned", "packet", "identity") else "metal"
                result = call("execute", id=scalar, inputs=inputs, device=device)
                report = result["accelerator"]
                assert result["results"] == expected, result
                assert report["cpu_compared"] == (name != "mul") and report["layout"] == layout
                assert report["threads"] == len(inputs) and report["kernel"] == code["digest"]
                print(report["device"], name, report["threads"], "matching rows")
                obtained.add("metal")
            else:
                result = call("execute", id=scalar, inputs=inputs, device="metal", error=True)
                assert result["error"] == "device_unavailable", result
        if require_gpu:
            assert obtained == {"metal", "branch", "packet", "gradient"}, obtained
        for name in ("fallible", "wide", "io", "recursive", "wrong", "mixed", "wrongCount"):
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
        tx = call("begin")["tx"]
        call("mutate", id=ids["dot"], tx=tx, body=["literal", "f32", 1.0])
        problem = call("execute", tx=tx, device="metal", id=ids["gradient"], inputs=features, error=True)
        assert problem["error"] == "differentiation"
        call("abort", tx=tx)
    with Client(mcp, db, "--no-cache") as client:
        fresh = client.call("compile", id=ids["branch"], emit="wgsl")
        assert fresh["ir"] == warm["ir"] and fresh["digest"] == warm["digest"]
        assert fresh["stats"]["query_reused"] == 0
        if sys.platform == "darwin":
            update = client.call("execute", id=ids["gradient"], inputs=features, device="metal")
            assert update["accelerator"]["cpu_compared"] and update["stats"]["query_reused"] == 0
            assert update["results"] == client.call("execute", id=ids["gradient"], inputs=features)["results"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--require-gpu", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.require_gpu)
