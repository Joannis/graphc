"""Cross-check real browser modules and the checked application host."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from browser_child import chrome, in_browser
from flow import create, trace
from service import Client, run
from semantic_library import claim, function, uid, unit
from specializations import a, b, stage
from variants import leaf, pair, payload, select, tree


def verify_child(root, modules, cases):
    script = """
import {webcrypto} from "node:crypto"
import {readFileSync} from "node:fs"
import {strict as assert} from "node:assert"
import {createGraphC} from "./graphc.mjs"
if (!globalThis.crypto) globalThis.crypto = webcrypto
const {modules,cases} = JSON.parse(readFileSync(new URL("./cases.json",import.meta.url)))
const compiled = {}
for (const [k,v] of Object.entries(modules)) {
  const wasm = Buffer.from(v.module,"base64")
  const run = await createGraphC(wasm,v.manifest)
  compiled[k] = run
  wasm[wasm.length-1] ^= 1
  await assert.rejects(createGraphC(wasm,v.manifest),/digest mismatch/)
}
for (const [k,args,expected] of cases)
  assert.deepEqual(compiled[k](args).result,expected)
assert.equal(compiled.times([2n**62n, 2n]).result,-(2n**63n))
assert.equal(compiled.times(["-9223372036854775808", 1]).result,-(2n**63n))
assert.throws(() => compiled.times([1.5, 1]))
assert.throws(() => compiled.times([1e20, 1]))
assert.throws(() => compiled.times([2n**63n, 1]))
assert.throws(() => compiled.times([1, 1],Uint8Array.of(3)))
assert.throws(() => compiled.walk([{empty:{}}]))
assert.throws(() => compiled.identity([{}]))
assert.throws(() => compiled.divide([5,0]),
    e => e.code==="division" && e.node===modules.divide.manifest.entry && e.site >= 0)
assert.equal(compiled.divide([17,-2]).result,-8)
const input = Uint8Array.of(0,128,255,90)
const copy = compiled.echo([],input,6)
assert.deepEqual([...copy.output],[65,66,...input])
assert.throws(() => compiled.echo([],input,5), e => e.code==="output_limit")
assert.deepEqual([...compiled.echo([]).output],[65,66])
"""
    (root / "cases.json").write_text(json.dumps({"modules": modules, "cases": cases}))
    path = root / "exercise.mjs"
    path.write_text(script)
    subprocess.run(["node", path], check=True, timeout=30)


def main(bin_dir, root, require_browser):
    db, cli, mcp = root / "browser.sqlite", bin_dir / "graphc", bin_dir / "graph-mcp"
    data = {"record": {"text": {"string": 8}, "e": {"enum": ["red", "green"]},
                       "ok": {"ok": "i16", "error": "bool"}, "data": {"vector": "u32", "capacity": 4},
                       "coords": {"array": "f32", "length": 2}, "x": "f64"}}
    left = ["call", "$walk", payload("left")]
    right = ["call", "$walk", payload("right")]
    echo = ["fold", 128, ["input_length"], 0, ["emit", ["byte", ["local", 1]]]]
    changes = [
        create("times", ["i64", "i64"], "i64", ["mul", a, b]),
        create("caller", ["i64"], "i64", ["add", ["call", "$times", a, 3], 7]),
        create("divide", ["i64", "i64"], "i64", ["div", a, b]),
        create("walk", [tree], "i64", select({"leaf": payload("n"), "pair": ["add", left, right]})),
        create("identity", [data], data, a),
        create("echo", [], "i64", trace("AB", echo), effects=["input", "output"]),
        create("native", ["bytes"], "i64", ["length", a], effects=["memory"]),
    ]
    with Client(mcp, db, "--allow-spec-changes") as client:
        call = client.call
        for change in changes:
            change["args"]["payload"].setdefault("effects", [])
        ids = stage(call, changes)
        modules = {}
        for k, node in ids.items():
            if k == "native":
                assert call("compile", id=node, emit="wasm", error=True)["error"] == "wasm"
                continue
            result = call("compile", id=node, emit="wasm")
            manifest = result["manifest"]
            assert manifest["format"] == "graphc.wasm/1" and result["encoding"] == "base64"
            binary = base64.b64decode(result["module"], validate=True)
            assert binary[:8] == b"\0asm\1\0\0\0"
            assert manifest["sha256"] == hashlib.sha256(binary).hexdigest()
            assert result["link_executions"] == 1
            assert result["stats"]["compilation_executions"] >= 1
            modules[k] = {"module": result["module"], "manifest": manifest}
        (root / "graphc.mjs").write_text(result["adapter"])
        warm = call("compile", id=ids["caller"], emit="wasm")
        assert warm["manifest"] == modules["caller"]["manifest"]
        assert warm["stats"]["compilation_executions"] == 0 and warm["link_executions"] == 1
        assert call("explain", id=ids["times"], query="wasm_object")["cache_status"] == "current"
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["times"], body=["add", a, b])
        updated = call("compile", tx=tx, id=ids["caller"], emit="wasm")
        assert updated["module"] != warm["module"]
        assert updated["stats"]["compilation_executions"] == 1
        assert updated["manifest"]["objects"][ids["caller"]] == warm["manifest"]["objects"][ids["caller"]]
        call("abort", tx=tx)
        row = dict(text="😀Å", e="green", ok={"ok": -271}, data=[2**32-1, 3], coords=[3.5, -0.5], x=-0.25)
        cases = []
        for k, args in [
            ("times", [-23456, 23]), ("caller", [7]), ("divide", [6, 2]),
            ("walk", [pair(pair(leaf(9), leaf(-3)), leaf(36))]),
            ("identity", [row]), ("identity", [dict(row, ok={"error": True})]),
        ]:
            cases.append([k, args, call("execute", id=ids[k], args=args)["result"]])
        # A CPU selection and its evidence do not transfer to unrelated backends.
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[function("inc", ["add", a, 1]),
                                       claim("inc", True, ["eq", ["result"], ["add", a, 1]]),
                                       unit("inc", 4, 5)])
        proposal = call("stdlib.propose", tx=tx, request={"subject": uid("inc"),
                        "description": {"key": "examples.increment", "description": "Increment"}})
        assert proposal["accepted"], proposal
        call("batch", tx=tx, changes=proposal["changes"])
        plan = call("stdlib.specialize", tx=tx, request={"input": "i64", "output": "i64", "effects": []})
        assert plan["status"] == "compatible", plan
        call("batch", tx=tx, changes=plan["changes"])
        for emit in ("wasm", "metal"):
            refusal = call("compile", tx=tx, id=plan["entry"], emit=emit, error=True)
            assert refusal["error"] == "stale_resolution", refusal
        call("abort", tx=tx)
    if shutil.which("node"):
        verify_child(root, modules, cases)
    else:
        print("Node.js unavailable, skipping additional frame ABI checks")
    web = root / "web"
    command = [cli, "build", db, "--root", ids["caller"], "--wasm", web]
    fresh = run(root, *command, "--no-cache")
    assert fresh["artifact"] == warm["manifest"]["sha256"]
    assert fresh["stats"]["query_reused"] == 0 and fresh["stats"]["compilation_executions"] == 3
    assert (web / "app.wasm").read_bytes() == base64.b64decode(warm["module"])
    run(root, *command, error="file")

    project = root / "app"
    project.mkdir()
    with Client(mcp, None, "--project", project, "--allow-spec-changes") as client:
        call = client.call
        call("app_init", template="command", checked=True)
        assert call("app_obligations")["semantic_obligations"]["enabled"]
        assert call("app_test")["ok"]
        native = call("app_preview")
        review = call("app_preview", wasm=True)
        assert review["review"] != native["review"]
        assert call("app_build", wasm=True, if_review=native["review"], error=True)["error"] == "conflict"
        first = call("app_build", wasm=True, if_review=review["review"])
        assert first["ok"] and first["written"]
    locked = run(project, cli, "build", "--locked", "--wasm")
    assert locked["artifact"] == first["artifact"] and locked["link_executions"] == 1
    assert locked["stats"]["compilation_executions"] == 0
    bundle = Path(locked["browser"])
    if chrome():
        types = {".wasm": "application/wasm", ".mjs": "text/javascript",
                 ".json": "application/json", ".html": "text/html"}
        assets = {"/" + path.name: (types[path.suffix], path.read_bytes()) for path in bundle.iterdir()}
        reply = in_browser(root, """
const {loadGraphC} = await import("/graphc.mjs")
const run = await loadGraphC()
const frame = document.createElement("iframe")
frame.src = "/index.html"
document.body ||= document.createElement("body")
document.body.appendChild(frame)
await new Promise(resolve => {frame.onload = resolve})
const el = id => frame.contentDocument.getElementById(id)
const wait = () => new Promise(resolve => setTimeout(resolve,15))
while (el("run").disabled && !el("error").textContent) await wait()
el("run").click()
while (el("result").hidden && !el("error").textContent) await wait()
if (el("error").textContent) throw Error(el("error").textContent)
return [run([]).result, JSON.parse(el("result").textContent)]
""", assets=assets)
        assert reply == [42, {"result": 42, "output": ""}], reply
        print("executed linked WebAssembly in Chromium and a browser Worker")
    else:
        assert not require_browser, "Chromium required"
        print("Chromium unavailable, skipping live page check")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--require-browser", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.require_browser)
