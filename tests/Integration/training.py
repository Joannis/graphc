"""Cross-check a live GraphC training run across native and browser targets."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

from browser_child import chrome, in_browser

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from fit import fit


def main(tools, root, browser, require_gpu):
    reports, assets = {}, {}
    for precision, backend in (("f32", "webgpu"), ("f64", "wasm")):
        path = root / backend
        path.mkdir()
        metal = sys.platform == "darwin" and precision == "f32"
        report = fit(tools, path, precision, metal, backend if browser else None)
        reports[backend] = report
        if browser:
            types = {".wasm": "application/wasm", ".mjs": "text/javascript", ".json": "application/json"}
            for file in Path(report["browser"]).iterdir():
                if file.suffix in types:
                    assets[f"/{backend}/{file.name}"] = (types[file.suffix], file.read_bytes())
        print(precision, report.get("device", "CPU"), report["loss"], report["weights"])
    assert reports["webgpu"]["expected"] == reports["wasm"]["expected"]
    active = False
    if browser and chrome():
        rows = reports["webgpu"]["batches"]
        answers = in_browser(root, "const rows = " + json.dumps(rows) + """\n
const cpu = await (await import("/wasm/graphc.mjs")).loadGraphC()
const wasm = rows.map(row => cpu(row).result)
if (!await navigator.gpu?.requestAdapter()) return {wasm}
const gpu = await (await import("/webgpu/graphc.mjs")).loadGraphCGPU()
const webgpu = await gpu(rows)
return {wasm, webgpu}
""", assets=assets)
        assert answers["wasm"] == reports["wasm"]["expected"]
        if "webgpu" in answers:
            assert answers["webgpu"]["results"] == answers["wasm"]
            assert answers["webgpu"]["accelerator"]["compared_words"] == 12
            print("WebGPU f32 and WebAssembly f64 matched both native training runs")
            active = "device" in reports["webgpu"]
    if require_gpu:
        assert active, "a live Metal device and Chromium with WebGPU are required"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--browser", action="store_true")
    parser.add_argument("--require-gpu", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(args.bin.resolve(), Path(work), args.browser or args.require_gpu, args.require_gpu)
