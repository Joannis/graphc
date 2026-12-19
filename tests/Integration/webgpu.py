"""Exercise the browser's checked WebGPU host against linked GraphC references."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import tempfile

from browser_child import chrome, in_browser
from flow import create, a, b
from service import Client, run
from specializations import stage


def application(tools, root):
    root.mkdir()
    with Client(tools / "graph-mcp", None, "--project", root, "--allow-spec-changes") as session:
        call = session.call
        call("app_init", template="command", checked=True)
        main = create("main", ["i32", "i32"], "i32", ["mul", a, b], effects=[])
        unit = {"op": "graph.add_test", "args": {"subject": "$main", "args": [6, 7], "expected": 42}}
        for name, changes in (("graph", [main]), ("tests", [unit])):
            (root / (name + ".json")).write_text(json.dumps({"changes": changes}))
        assert call("app_obligations")["semantic_obligations"]["enabled"]
        assert call("app_test")["ok"]
        native, wasm = call("app_preview"), call("app_preview", wasm=True)
        both = call("app_preview", webgpu=True, wasm=True, error=True)
        assert both["error"] == "target"
        review = call("app_preview", webgpu=True)
        assert review["target"] == "webgpu" and "browser" not in review
        assert review["link_executions"] == 1 and not review["written"]
        for other in (wasm, native):
            assert review["review"] != other["review"]
            assert call("app_build", webgpu=True, if_review=other["review"], error=True)["error"] == "conflict"
        built = call("app_build", webgpu=True, if_review=review["review"])
        assert built["written"] and built["kernel"] == review["kernel"]
        assert built["artifact"] == review["artifact"] and built["review"] == review["review"]
    locked = run(root, tools / "graphc", "build", "--locked", "--webgpu")
    assert locked["artifact"] == built["artifact"] and locked["link_executions"] == 1
    assert locked["stats"]["compilation_executions"] == 0
    return Path(locked["browser"])


def main(tools, root, require):
    db, cli, mcp = root / "gpu.sqlite", tools / "graphc", tools / "graph-mcp"
    vec = {"array": "f32", "length": 2}
    product = {"record": {"p": vec, "y": "f32"}}
    transform = ["map", ["lambda", ["x"], ["mul", ["ref", "x"], b]], ["field", a, "p"]]
    scaled = ["block", ["return", ["with", a, "p", transform]]]
    rows = [[{"p": [i/2.0, -0.5], "y": 2.0}, -i*0.25] for i in range(65)]
    with Client(mcp, db, "--allow-spec-changes") as client:
        call = client.call
        ids = stage(call, [
            create("scale", [product, "f32"], product, scaled),
            create("add", ["i32", "i32"], "i32", ["add", a, b], effects=[]),
            create("bits", ["u32", "u32"], "u32", ["bit_or", a, b], effects=[]),
            create("unsupported", ["f64"], "f64", a, effects=[]),
        ])
        def bundle(name):
            return call("compile", id=ids[name], emit="webgpu")

        first = bundle("scale")
        manifest = first["manifest"]
        assert first["target"] == first["format"] == "webgpu"
        assert manifest["format"] == "graphc.webgpu/1"
        assert manifest["layout"]["input_words"] == [3, 1]
        assert manifest["layout"]["output_words"] == 3
        assert manifest["layout"]["requires_cpu_check"]
        assert manifest["kernel"] == call("compile", id=ids["scale"], emit="wgsl")["digest"]
        assert manifest["shader_sha256"] == hashlib.sha256(manifest["shader"].encode()).hexdigest()
        assert manifest["sha256"] == hashlib.sha256(base64.b64decode(first["module"])).hexdigest()
        warm = bundle("scale")
        assert warm["manifest"] == manifest and warm["module"] == first["module"]
        assert warm["stats"]["query_executions"] == 0 and warm["link_executions"] == 1
        assert call("compile", id=ids["unsupported"], emit="webgpu", error=True)["error"] == "accelerator"
        other, bits = bundle("add"), bundle("bits")
        expected = call("execute", id=ids["scale"], inputs=rows)["results"]
        tx = call("begin")["tx"]
        call("mutate", id=ids["scale"], body=a, tx=tx)
        edited = call("compile", tx=tx, id=ids["scale"], emit="webgpu")
        for field in ("sha256", "kernel", "bundle"):
            assert edited["manifest"][field] != manifest[field]
        call("abort", tx=tx)
    web = root / "web"
    fresh = run(root, cli, "build", db, "--root", ids["scale"], "--webgpu", web, "--no-cache")
    assert fresh["artifact"] == manifest["bundle"]
    assert json.loads((web / "manifest.json").read_text()) == manifest
    assert fresh["stats"]["query_reused"] == 0 and fresh["stats"]["compilation_executions"] > 0
    app = application(tools, root / "app")
    live = False
    if chrome():
        types = {".wasm": "application/wasm", ".mjs": "text/javascript",
                 ".json": "application/json", ".html": "text/html"}
        assets = {"/" + path.name: (types[path.suffix], path.read_bytes()) for path in app.iterdir()}
        inputs = {"rows": rows, "wrong": other["manifest"],
                  "float": [first["module"], manifest], "unsigned": [bits["module"], bits["manifest"]]}
        assets["/samples"] = ("application/json", json.dumps(inputs).encode())
        observed = in_browser(root, """
const {loadGraphCGPU,createGraphCGPU,loadGraphC} = await import("/graphc.mjs")
const samples = await (await fetch("/samples")).json()
const bytes = await (await fetch("/app.wasm")).arrayBuffer()
const manifest = await (await fetch("/manifest.json")).json()
const rejects = async (fn,part) => {
  try { await fn() }
  catch(e) { if ((e.code || String(e)).includes(part)) return e; throw e }
  throw Error("accepted " + part)
}
await rejects(() => loadGraphC(),"incompatible browser module")
await rejects(() => createGraphCGPU(bytes,{...manifest, shader:"oops"}),"shader digest")
const shape = {...manifest.layout,input_words:[1,2]}
await rejects(() => createGraphCGPU(bytes,{...manifest, layout:shape}),"stride")
const signed = structuredClone(manifest)
signed.layout.interface.params[1] = "u32"
await rejects(() => createGraphCGPU(bytes,signed),"incompatible GPU type")
const damaged = bytes.slice(0)
new Uint8Array(damaged)[0] ^= 1
await rejects(() => createGraphCGPU(damaged,manifest),"module digest")
const execute = await loadGraphCGPU()
await rejects(() => execute([]),"1..256")
await rejects(() => execute(Array(257).fill([2,3])),"1..256")
await rejects(() => execute([[2]]),"argument count")
await rejects(() => execute([[2147483648,1]]),"outside i32")
if (!await navigator.gpu?.requestAdapter()) {
  await rejects(() => execute([[6,7]]),"device_unavailable")
  return null
}
// A valid add shader may agree at some inputs. Compare all rows, never
// returning a partial batch on the first disagreement.
const wrong = await createGraphCGPU(bytes,{...manifest,shader:samples.wrong.shader,
  shader_sha256:samples.wrong.shader_sha256,kernel:samples.wrong.kernel})
const mismatch = await rejects(() => wrong([[2,2],[6,7]]),"device_mismatch")
const batch = [[-2147483648, -1], [2147483647,2], [-3,4], [6,7]]
const pending = execute(batch)
batch[1][1] = -9
const result = await pending
const run = async ([base64,desc],data) => {
  const wasm = Uint8Array.from(atob(base64),c => c.charCodeAt(0))
  const fn = await createGraphCGPU(wasm,desc)
  return fn(data)
}
const scaled = await run(samples.float,samples.rows)
const bits = await run(samples.unsigned,[[2147483648,2147483647]])
const frame = document.createElement("iframe")
frame.src = "/index.html"
document.body ||= document.createElement("body")
document.body.appendChild(frame)
await new Promise(resolve => {frame.onload = resolve})
const el = id => frame.contentDocument.getElementById(id)
const wait = () => new Promise(resolve => setTimeout(resolve,15))
while (el("run").disabled && !el("error").textContent) await wait()
el("args").value = "[[6,7],[1,-1]]"
el("run").click()
while (el("result").hidden && !el("error").textContent) await wait()
if (el("error").textContent) throw Error(el("error").textContent)
return {result,scaled,bits,page:JSON.parse(el("result").textContent),row:mismatch.row}
""", assets=assets, timeout=60)
        if observed is not None:
            assert observed["row"] == 1
            assert observed["result"]["results"] == [-2**31, -2, -12, 42]
            assert observed["scaled"]["results"] == expected
            assert observed["scaled"]["accelerator"]["compared_words"] == 195
            assert observed["bits"]["results"] == [2**32-1]
            assert observed["page"]["results"] == [42, -1]
            assert observed["page"]["accelerator"]["reference"] == "wasm"
            live = True
            print("WebGPU + WebAssembly checked 65 product rows, signed and unsigned boundaries and a Worker batch")
    if not live:
        assert not require, "Chromium with a live WebGPU adapter required"
        print("WebGPU unavailable, skipping live batch checks")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--require-gpu", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(args.bin.resolve(), Path(work), args.require_gpu)
