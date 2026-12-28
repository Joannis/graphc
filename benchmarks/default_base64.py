#!/usr/bin/env python3
"""Exercise the pinned Base64 CLI in a standalone child, with an optional 128 MiB arm."""

import argparse
import base64
import json
from pathlib import Path
import random
import resource
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from stdlib.encoding import encoding_package
from stdlib.graph import call, uid


def source(byte_codec=False):
    view = ["input_view"]
    borrowed = ["borrow", ["local", 0]]
    encode = ["let", call("std.encoding.base64_encode", view), ["emit_bytes", borrowed]]
    decode = ["let", ["utf8", view], ["let", call("std.encoding.base64_decode", borrowed),
                                        ["emit_bytes", borrowed]]]
    if byte_codec:
        encode = ["let", ["base64_encode", "bytes", view], ["emit_bytes", borrowed]]
        decode = ["let", ["base64_decode", view], ["emit_bytes", borrowed]]
    changes = [
        {"op": "graph.create", "args": {"kind": "function", "id": entry["id"], "name": entry["name"], "payload": entry["payload"]}}
        for entry in encoding_package("2.2.0").functions.values()
        if not byte_codec and entry["name"].startswith("base64_")
    ]
    changes.append({"op": "graph.create", "args": {
        "id": uid("cli.main"), "name": "main", "kind": "function",
        "payload": {"interface": {"params": ["bool"], "result": "i64"},
                    "effects": ["input", "memory", "output"],
                    "body": ["if", ["arg", 0], encode, decode]},
    }})
    return json.dumps({"changes": changes, "summary_only": True}).encode()


def run(cli, directory, memory, repeats, byte_codec, meter=None):
    opts = [directory / "app.db", "-O2", "--jobs", "3", "--policy", "default",
            "--no-mutation-testing"]
    if memory:
        opts.extend(["--memory-bytes", str(memory)])
    subprocess.run([cli, "apply", *opts], input=source(byte_codec), capture_output=True, check=True)
    executable = directory / "codec"
    subprocess.run([cli, "build", *opts, "--entry", "main", "--exe", executable],
                   capture_output=True, check=True)
    payload = random.Random(310).randbytes(8 * 1024 * 1024)
    encoded = base64.b64encode(payload)
    samples = []
    for name, argument, incoming, expected in (
        ("encode", "true", payload, encoded), ("decode", "false", encoded, payload)
    ):
        for _ in range(repeats):
            before = resource.getrusage(resource.RUSAGE_CHILDREN)
            start = time.monotonic()
            command = [executable, argument]
            if meter:
                command.insert(0, meter)
            result = subprocess.run(command, input=incoming, capture_output=True)
            end = time.monotonic()
            after = resource.getrusage(resource.RUSAGE_CHILDREN)
            samples.append({"direction": name, "wall_ms": (end - start) * 1000,
                            "cpu_ms": (after.ru_utime + after.ru_stime -
                                       before.ru_utime - before.ru_stime) * 1000,
                            "returncode": result.returncode, "correct": result.stdout == expected,
                            "stderr": result.stderr.decode(errors="replace")})
            if meter:
                lines = result.stderr.decode(errors="replace").splitlines()
                wall, cpu, rss = map(float, lines[-1].split())
                samples[-1].update(wall_ms=wall * 1000, cpu_ms=cpu * 1000,
                                   peak_rss_bytes=int(rss * (1 if sys.platform == "darwin" else 1024)),
                                   stderr="\n".join(lines[:-1]))
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--memory-bytes", type=int)
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--byte-codec", action="store_true")
    parser.add_argument("--meter", type=Path, help="optionally run each child under bench/runmeter.c")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        samples = run(args.bin.resolve() / "graphc", Path(directory), args.memory_bytes,
                      args.repeats, args.byte_codec, args.meter.resolve() if args.meter else None)
    print(json.dumps(samples, indent=2))
    if not all(row["returncode"] == 0 and row["correct"] for row in samples):
        sys.exit(1)


if __name__ == "__main__":
    main()
