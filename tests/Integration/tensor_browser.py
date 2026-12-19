"""Cross-check packed tensor bundles through WebAssembly, WebGPU and the page worker."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import tempfile

from browser_child import chrome, in_browser
from service import Client, run
from specializations import stage
from tensor import binary, step, tensor


def damaged(raw, manifest, field, new):
    # Recompute the outer checksum so the adapter actually has to validate
    # the descriptor. Never run the modified bundle.
    end = 8 + int.from_bytes(raw[4:8], "big")
    header = json.loads(raw[8:end])
    header["layout"]["steps"][0][field] = new
    metadata = json.dumps(header, separators=(",", ":")).encode()
    data = raw[:4] + len(metadata).to_bytes(4, "big") + metadata + raw[end:]
    return [base64.b64encode(data).decode(),
            dict(manifest, bytes=len(data), sha256=hashlib.sha256(data).hexdigest())]


def main(tools, root, require):
    cli, mcp, db = tools / "graphc", tools / "graph-mcp", root / "tensors.sqlite"
    assets = {}
    mime = {".json": "application/json", ".mjs": "text/javascript", ".html": "text/html",
            ".bin": "application/octet-stream"}
    with Client(mcp, db, "--allow-spec-changes") as session:
        call = session.call
        sample = call("describe", topic="tensor")
        refs = stage(call, sample["changes"] + [
            binary("add", "add"), binary("sub", "sub"),
            tensor("wide", [("i32", [2731, 3]), ("i32", [])],
                   [step("map", 0, 1, kernel="$add"),
                    step("reduce", 2, axis=1, kernel="$sub", order="tree"),
                    step("reduce", 2, axis=1, kernel="$sub", order="left"),
                    step("reshape", 3, shape=[1, 2731]),
                    step("transpose", 5, axes=[1, 0]),
                    step("broadcast", 6, shape=[2731, 2])], [3, 4, 7]),
            tensor("shape", [("i64", [2])], [step("transpose", 0, axes=[0])], [1])])
        dense, shapes = refs["dense"], sample["shapes"]
        call("compile", id=dense, emit="webgpu", error=True)
        call("compile", id=refs["add"], emit="webgpu", shapes=shapes, error=True)
        call("compile", id=dense, emit="object", shapes=shapes, error=True)
        bad = call("compile", id=dense, emit="wasm", shapes=[[2, 3], [4, 2], [2]], error=True)
        assert bad["error"] == "tensor"
        for name, fmt in (("dense", "webgpu"), ("dense", "wasm"), ("wide", "webgpu"),
                          ("wide", "wasm"), ("shape", "wasm")):
            extra = dict(shapes=shapes) if name == "dense" else {}
            parameters = ["--shapes", json.dumps(shapes)] if name == "dense" else []
            info = call("compile", id=refs[name], emit=fmt, **extra)
            warm = call("compile", id=refs[name], emit=fmt, **extra)
            manifest = info["manifest"]
            assert manifest["format"] == "graphc.tensor-browser/1"
            assert warm["manifest"] == manifest and warm["module"] == info["module"]
            assert not warm["stats"]["query_executions"]
            assert warm["link_executions"] == (0 if name == "shape" else 2)
            tag = name + fmt
            folder = root / tag
            report = run(root, cli, "build", db, "--root", refs[name], "--" + fmt, folder,
                         "--no-cache", *parameters)
            assert report["artifact"] == manifest["bundle"]
            assert not report["stats"]["query_reused"]
            assert report["link_executions"] == warm["link_executions"]
            assert manifest == json.loads((folder / "manifest.json").read_text())
            raw = (folder / "kernels.bin").read_bytes()
            assert raw[:4] == b"GCT\x01" and raw == base64.b64decode(info["module"])
            assert hashlib.sha256(raw).hexdigest() == manifest["sha256"]
            for path in folder.iterdir():
                assets["/" + tag + "/" + path.name] = (mime[path.suffix], path.read_bytes())
            if tag == "densewebgpu":
                malformed = [
                    damaged(raw, manifest, "strides", [[3, 0, 1], [0, 1, 99]]),
                    damaged(raw, manifest, "args", [1, 3]),
                    damaged(raw, manifest, "kernel", refs["add"]),
                    damaged(raw, manifest, "grids", 0),
                    damaged(raw, manifest, "iteration", [65536]*7),
                    damaged(raw, manifest, "order", "arbitrary")]
        assets["/args"] = ("application/json", json.dumps(sample["args"]).encode())
        assets["/malformed"] = ("application/json", json.dumps(malformed).encode())

    if not chrome():
        assert not require, "Chromium with WebGPU required"
        return
    results = in_browser(root, """
const {createGraphCTensor,loadGraphCTensor} = await import("/densewebgpu/graphc.mjs")
const rejects = async action => {
  try { await action() } catch (error) { if (error instanceof TypeError) return }
  throw Error("expected a tensor validation failure")
}
const base = name => new URL("/" + name + "/",location.href)
const malformed = await (await fetch("/malformed")).json()
for (const [encoded,manifest] of malformed) {
  const bundle = Uint8Array.from(atob(encoded),x=>x.charCodeAt(0))
  await rejects(()=>createGraphCTensor(bundle,manifest))
}
const args = await (await fetch("/args")).json()
const cpu = await loadGraphCTensor(base("densewasm"))
const matrix = await cpu(args)
await rejects(()=>cpu([args[0],args[1],{shape:[2],values:[1]}]))
const frozen = structuredClone(args)
const deferred = cpu(frozen)
frozen[2].values.fill(0)
if (JSON.stringify(await deferred)!==JSON.stringify(matrix)) throw Error("mutable input retained")
const shape = await loadGraphCTensor(base("shapewasm"))
const exact = await shape([{shape:[2],values:["-9223372036854775808","9223372036854775807"]}])
if (exact.executed_calls || exact.results[0].values[1] !== 9223372036854775807n) throw Error("scalar lost")
const input = [{shape:[2731,3],values:Array.from({length:8193},(_,i)=>i)}, {shape:[],values:[2]}]
const wide = await (await loadGraphCTensor(base("widewasm")))(input)
if (wide.executed_grids !== 6 || wide.executed_calls !== 19117) throw Error("wrong execution counts")
for (let i=0; i<2731; ++i) {
  const expected = -5-3*i
  if (wide.results[0].values[i] !== expected || wide.results[1].values[i] !== expected ||
      wide.results[2].values[i*2] !== expected || wide.results[2].values[i*2+1] !== expected)
    throw Error("wrong row " + i)
}
if (!await navigator.gpu?.requestAdapter()) return {matrix}
const gpu = await (await loadGraphCTensor(base("widewebgpu")))(input)
if (JSON.stringify(gpu.results) !== JSON.stringify(wide.results) || gpu.wasm_compared !== 19117)
  throw Error("wrong device result")
const frame = document.createElement("iframe")
frame.src = "/densewebgpu/index.html"
document.body ||= document.createElement("body")
document.body.appendChild(frame)
await new Promise(resolve=>{frame.onload=resolve})
const el = id=>frame.contentDocument.getElementById(id)
const wait = ()=>new Promise(resolve=>setTimeout(resolve,15))
while (el("run").disabled && !el("error").textContent) await wait()
el("args").value = JSON.stringify(args)
el("run").click()
while (el("result").hidden && !el("error").textContent) await wait()
if (el("error").textContent) throw Error(el("error").textContent)
return {matrix,page:JSON.parse(el("result").textContent),compared:gpu.wasm_compared}
""", assets=assets, timeout=90)
    assert results["matrix"]["results"][0]["values"] == sample["expected"]
    if "page" in results:
        assert results["page"]["results"] == results["matrix"]["results"]
        assert results["page"]["wasm_compared"] == 24
        assert results["compared"] == 19117
        print("Chromium verified 19,117 tensor calls and 24 page worker calls against WebAssembly")
    else:
        assert not require, "live WebGPU unavailable"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--require-gpu", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(args.bin.resolve(), Path(work), args.require_gpu)
