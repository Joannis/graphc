"""Lower and supervise optional native devices. Hardware runs are opt-in."""
import argparse
import json
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

from flow import a, b, create
from live import edit
from service import Client, run
from specializations import stage
from tensor import arg, step, tensor

BACKENDS = ("adreno", "cuda", "rocm", "qnn")


def wire(value):
    def size(n):
        return struct.pack(">I", n)

    if isinstance(value, bool):
        return b"\x02" if value else b"\x01"
    if isinstance(value, int):
        return b"\x03" + struct.pack(">q", value)
    if isinstance(value, bytes):
        return b"\x04" + size(len(value)) + value
    if isinstance(value, list):
        return b"\x05" + size(len(value)) + b"".join(map(wire, value))
    items = sorted((key.encode(), field) for key, field in value.items())
    return b"\x06" + size(len(items)) + b"".join(
        size(len(key)) + key + wire(field) for key, field in items)


def decoder(worker):
    def send(payload):
        return subprocess.run([worker], input=payload, capture_output=True, check=True,
                              timeout=10).stdout

    failed = send(b"")
    stamp = failed.split(b"worker\x04")[-1]
    assert b"encoding" in failed and struct.unpack(">I", stamp[:4])[0] == len(stamp) - 4
    request = {
        "backend": b"cuda", "worker": stamp[4:], "format": b"graphc.device/1", "threads": 2,
        "columns": [[7, 9], [4, 3]], "input_words": [1, 1], "output_words": 1,
        "grid": False, "source": b"synthetic test source",
    }
    for change, message in [
        ({"worker": b"old"}, b"implementation mismatch"),
        ({"backend": b"rocm"}, b"implementation mismatch"),
        ({"threads": 257}, b"batch shape"),
        ({"grid": True, "output_words": 2}, b"batch shape"),
        ({"input_words": [64, 1], "columns": [[0] * 128, [1, 2]]}, b"column shape"),
        ({"columns": [[7, 9], [1, 2**32]]}, b"column word"),
        ({"source": b"bad\0source"}, b"batch shape"),
    ]:
        answer = send(b"GCV\x01" + wire(request | change))
        assert b"protocol" in answer and message in answer, answer
    answer = send(b"GCV\x01" + wire(request))
    assert b"Synthetic test device" in answer and b"Synthetic SDK diagnostic" not in answer


def main(cli, fixture, required, root):
    db = root / "devices.sqlite"
    mcp = cli.with_name("graph-mcp")
    flags = ["--timeout-ms", "20000", "--allow-spec-changes"]
    with Client(mcp, db, *flags) as client:
        call = client.call
        ids = stage(call, [
            create("mul", ["i32", "i32"], "i32", ["mul", a, b], effects=[]),
            create("signed", ["i32", "i32"], "i32", ["if", ["lt", a, b], a, b], effects=[]),
            create("fp", ["f32", "f32"], "f32", ["mul", a, b], effects=[]),
            create("caller", ["f32", "f32"], "f32",
                   ["add", ["call", "$fp", a, b], ["literal", "f32", 1.5]], effects=[]),
            tensor("grid", [("i32", [65]), ("i32", [65])],
                   [step("map", 0, 1, kernel="$mul")], [2]),
            tensor("fpgrid", [("f32", [65]), ("f32", [65])],
                   [step("map", 0, 1, kernel="$fp")], [2]),
            tensor("mixed", [("f32", [65]), ("f32", [65])],
                   [step("map", 0, 1, kernel="$fp"), step("map", 2, 1, kernel="$fp")], [3]),
        ])
        first, plans = {}, {}
        for backend in BACKENDS:
            kernel = call("compile", id=ids["caller"], emit=backend)
            assert kernel["target"] == kernel["format"] == backend
            assert kernel["layout"]["requires_cpu_check"]
            source = kernel["ir"]
            token = ("graphc.qnn/1" if backend == "qnn" else
                     "__kernel void" if backend == "adreno" else 'extern "C" __global__ void')
            assert token in source
            if backend == "qnn":
                assert "\nmul " in source and "\nadd " in source and "\nconstant " in source
                assert call("compile", id=ids["mul"], emit=backend, error=True)["error"] == "accelerator"
            else:
                assert "if (lane >= lanes) return;" in source
                signed = call("compile", id=ids["signed"], emit=backend)
                assert ("as_int(" if backend == "adreno" else "^ 2147483648u") in signed["ir"]
            warm = call("compile", id=ids["caller"], emit=backend)
            assert warm["digest"] == kernel["digest"] and warm["stats"]["query_reused"] > 0
            first[backend] = kernel["digest"]

            plan = call("tensor_plan", id=ids["fpgrid"], device=backend)
            plans[backend] = plan["plan"]
            assert plan["devices"] == [backend] and plan["manifest"]["device_worker"]
            assert plan["manifest"]["shaders"][ids["fp"] + "/" + backend]
            worker = cli.with_name("graph-device-" + backend)
            if backend in required:
                rows = [[float(i % 7), -0.5] for i in range(65)]
                result = call("execute", id=ids["caller"], inputs=rows, device=backend)
                assert result["accelerator"]["backend"] == backend
                assert result["accelerator"]["cpu_compared"]
                assert result["results"] == [x * y + 1.5 for x, y in rows]
                grid = call("execute", id=ids["fpgrid"],
                            args=[arg([65], *(x for x, _ in rows)), arg([65], *([-0.5] * 65))],
                            device=backend, if_plan=plan["plan"])
                assert grid["results"][0]["values"] == [x * y for x, y in rows]
                assert grid["cpu_compared"] == 65 and grid["hardware"]
                print(f"{backend}: checked hardware {grid['hardware']}")
            elif not worker.is_file():
                failed = call("execute", id=ids["caller"], args=[1, 2], device=backend, error=True)
                assert failed["error"] == "device_unavailable"

        mixed = call("tensor_plan", id=ids["mixed"], devices=["cuda", "rocm"])
        assert mixed["devices"] == ["cuda", "rocm"]
        assert set(mixed["manifest"]["shaders"]) == {ids["fp"] + "/cuda", ids["fp"] + "/rocm"}
        edit(call, ids["fp"], ["sub", a, b])
        updated = {backend: call("compile", id=ids["caller"], emit=backend) for backend in BACKENDS}
        assert all(updated[b]["digest"] != first[b] for b in BACKENDS)
        stale = call("execute", id=ids["fpgrid"], device="qnn", if_plan=plans["qnn"],
                     args=[arg([65], *([0] * 65))] * 2, error=True)
        assert stale["error"] == "stale_plan"

    with Client(mcp, db, *flags, "--no-cache") as client:
        for backend, warm in updated.items():
            fresh = client.call("compile", id=ids["caller"], emit=backend)
            assert fresh["digest"] == warm["digest"] and fresh["ir"] == warm["ir"]
            assert fresh["stats"]["query_reused"] == 0

    gate = root / "policy.json"
    gate.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": [
        {"op": "graph.validate_translation", "id": ids["mul"], "request": {"stage": "gpu_mlir"}}
    ]}))
    with Client(mcp, db, *flags, "--policy-file", gate) as client:
        for backend in BACKENDS:
            assert client.call("execute", id=ids["mul"], args=[7, 4], device=backend,
                               error=True)["error"] == "policy"

    if fixture:
        decoder(fixture)
        local = root / "synthetic"
        local.mkdir()
        for binary in (cli, mcp, mcp.with_name("graph-runner")):
            shutil.copy2(binary, local / binary.name)
        shutil.copy2(fixture, local / "graph-device-cuda")
        with Client(local / mcp.name, db, *flags) as client:
            call = client.call
            result = call("execute", id=ids["mul"], inputs=[[7, 4], [-3, 5]], device="cuda")
            assert result["results"] == [28, -15]
            assert result["accelerator"]["cpu_compared"]
            assert result["accelerator"]["device"] == "Synthetic test device"
            failed = call("execute", id=ids["mul"], inputs=[[7, 4], [99, 5]], device="cuda", error=True)
            assert failed["error"] == "device_mismatch" and "row 1" in failed["message"]
            plan = call("tensor_plan", id=ids["grid"], devices=["cuda"])
            grid = call("execute", id=ids["grid"], devices=["cuda"], if_plan=plan["plan"],
                        args=[arg([65], *range(65)), arg([65], *([2] * 65))])
            assert grid["results"][0]["values"] == list(range(0, 130, 2))
            assert grid["cpu_compared"] == 65
        actual = run(root, local / cli.name, "run", db, "--root", ids["mul"],
                     "--device", "cuda", "--", "7", "4")
        assert actual["result"] == 28 and actual["accelerator"]["cpu_compared"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--fixture", type=Path)
    parser.add_argument("--require-device", action="append", choices=BACKENDS, default=[])
    options = parser.parse_args()
    cli = options.bin.resolve()
    if cli.is_dir():
        cli /= "graphc"
    with tempfile.TemporaryDirectory() as work:
        main(cli, options.fixture.resolve() if options.fixture else None, options.require_device,
             Path(work))
