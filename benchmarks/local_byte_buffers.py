#!/usr/bin/env python3
"""Compare arena and preview -O3 lowering in isolated parsing workers."""

import argparse
import json
from pathlib import Path
import random
import re
import statistics
import subprocess
import sys
import tempfile
import time


def parser_body():
    # Stage four digits from a DDDD\n record, then interpret the field.
    def byte_at(offset):
        return ["byte", ["add", ["ref", "start"], offset]]

    append = [["do", ["push", ["local", 0], byte_at(i)]] for i in range(4)]
    digit = ["ref", "digit"]
    decimal = ["block", ["bind", "digit", ["at", ["ref", "field"], ["local", 1]]],
               ["return", ["assert", ["and", ["ge", digit, 48], ["le", digit, 57]],
                           ["add", ["mul", ["local", 0], 10], ["sub", digit, 48]]]]]
    row = ["block", ["bind", "sum", ["local", 0]],
           ["bind", "start", ["mul", ["local", 1], 5]],
           ["do", ["assert", ["eq", byte_at(4), 10], 0]],
           ["bind", "field", ["alloc", "bytes", 4]],
           ["do", ["mut", ["ref", "field"], ["block", *append, ["return", 0]]]],
           ["return", ["add", ["ref", "sum"], ["fold", 4, 4, 0, decimal]]]]
    length = ["input_length"]
    return ["assert", ["eq", ["rem", length, 5], 0],
            ["fold", 1_000_000, ["div", length, 5], 0, row]]


def packets_body():
    # Six-byte packets hold a width flag, two or four payload bytes, and a
    # checksum. Strip the first payload byte's flag before summing the field.
    def byte_at(offset):
        return ["byte", ["add", ["ref", "start"], offset]]

    mut = ["local", 0]
    extra = ["block", ["do", ["push", mut, byte_at(3)]], ["return", ["push", mut, byte_at(4)]]]
    fill = ["block", ["do", ["push", mut, byte_at(1)]], ["do", ["push", mut, byte_at(2)]],
            ["do", ["if", ["ne", ["bit_and", byte_at(0), 1], 0], extra, 0]],
            ["return", ["put", mut, 0, ["bit_and", ["at", mut, 0], 127]]]]
    payload = ["ref", "payload"]
    total = ["ref", "total"]
    checksum = ["fold", 4, ["length", payload], 0,
                ["add", ["local", 0], ["at", payload, ["local", 1]]]]
    row = ["block", ["bind", "sum", ["local", 0]], ["bind", "start", ["mul", ["local", 1], 6]],
           ["bind", "payload", ["alloc", "bytes", 4]], ["do", ["mut", payload, fill]],
           ["bind", "total", checksum],
           ["return", ["assert", ["eq", ["bit_and", total, 255], byte_at(5)],
                       ["add", ["ref", "sum"], total]]]]
    length = ["input_length"]
    return ["assert", ["eq", ["rem", length, 6], 0],
            ["fold", 1_000_000, ["div", length, 6], 0, row]]


MARKERS = b":,;\n"


def markers_body():
    # Retain one delimiter table while scanning marker slots in a wire stream.
    table, index = ["ref", "markers"], ["local", 1]
    append = [["do", ["push", ["local", 0], value]] for value in MARKERS]
    match = ["eq", ["byte", index], ["at", table, ["rem", index, len(MARKERS)]]]
    return ["block", ["bind", "markers", ["alloc", "bytes", len(MARKERS)]],
            ["do", ["mut", table, ["block", *append, ["return", 0]]]],
            ["return", ["fold", 4_000_000, ["input_length"], 0,
                        ["add", ["local", 0], ["if", match, 1, 0]]]]]


BODIES = {"decimal": parser_body, "packets": packets_body, "markers": markers_body}


def fixture(workload, rows):
    if workload == "decimal":
        raw = "".join(f"{(i * 73 + 19) % 10_000:04d}\n" for i in range(rows)).encode()
        return raw, sum(map(int, raw.splitlines()))
    if workload == "markers":
        raw = (MARKERS + b"x,;x:x;x") * (rows // 3) + MARKERS * (rows % 3)
        return raw, sum(value == MARKERS[i % len(MARKERS)] for i, value in enumerate(raw))
    raw = bytearray()
    rng = random.Random(9713)
    for i in range(rows):
        payload = rng.randbytes(4)
        wide = i % 2
        total = sum(payload[:4 if wide else 2]) - (payload[0] & 128)
        raw.extend(bytes([wide]) + payload + bytes([total % 256]))
    expected = sum((raw[i + 1] % 128) + raw[i + 2] +
                   (raw[i + 3] + raw[i + 4] if raw[i] else 0) for i in range(0, len(raw), 6))
    return raw, expected


def seed(cli, db, flags=(), workload="decimal"):
    graph = {"summary_only": True, "changes": [{"op": "graph.create", "args": {
        "id": "6fe6ba4d-bbac-4792-8b78-0a7e58a4c525", "name": f"parse_{workload}", "kind": "function",
        "payload": {"interface": {"params": [], "result": "i64"}, "effects": ["input", "memory"],
                    "body": BODIES[workload]()}}}]}
    subprocess.run([cli, "apply", db, "-O3", *flags], input=json.dumps(graph).encode(),
                   stdout=subprocess.PIPE, check=True)


def sample(cli, db, flags, workload, raw, expected, measured):
    command = [cli, "run", db, "-O3", *flags, "--entry", f"parse_{workload}", "--stdin", "--timeout-ms", "30000"]
    mac = sys.platform == "darwin"
    if measured:
        command = ["/usr/bin/time", "-l" if mac else "-v", *command]
    start = time.monotonic_ns()
    result = subprocess.run(command, input=raw, capture_output=True, check=True)
    wall_ms = (time.monotonic_ns() - start) / 1e6
    reply = json.loads(result.stdout)
    assert reply["result"] == expected, reply
    if not measured:
        return reply["memory"]
    stderr = result.stderr.decode()
    pattern = (r"(\d+)\s+maximum resident set size" if mac else
               r"Maximum resident set size \(kbytes\):\s+(\d+)")
    rss = re.search(pattern, stderr)
    cpu_patterns = ((r"([\d.]+) user", r"([\d.]+) sys") if mac else
                    (r"User time \(seconds\):\s+([\d.]+)", r"System time \(seconds\):\s+([\d.]+)"))
    cpu = [re.search(pattern, stderr) for pattern in cpu_patterns]
    if not rss or not all(cpu):
        raise RuntimeError(stderr)
    return {"wall_ms": wall_ms, "cpu_ms": 1000 * sum(float(value[1]) for value in cpu),
            "peak_rss_bytes": int(rss[1]) * (1 if mac else 1024)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-bin", type=Path, help="defaults to --bin")
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--workload", choices=BODIES, default="decimal")
    parser.add_argument("--rows", default=500_000, type=int)
    parser.add_argument("--samples", default=9, type=int)
    args = parser.parse_args()
    if not 1 <= args.rows <= 1_000_000 or args.samples < 1:
        parser.error("expected 1..1000000 rows and at least one sample")
    raw, expected = fixture(args.workload, args.rows)
    bins = {"baseline": ((args.baseline_bin or args.bin).resolve() / "graphc", ()),
            "candidate": (args.bin.resolve() / "graphc", ("--local-byte-buffers",))}
    with tempfile.TemporaryDirectory() as work:
        dbs = {key: Path(work) / f"{key}.sqlite" for key in bins}
        arena = {}
        samples = {key: [] for key in bins}
        for key, (cli, flags) in bins.items():
            seed(cli, dbs[key], flags, args.workload)
            arena[key] = sample(cli, dbs[key], flags, args.workload, raw, expected, measured=False)
        assert arena["baseline"] == arena["candidate"], arena
        for i in range(args.samples):
            for key in (bins if i % 2 == 0 else reversed(bins)):
                cli, flags = bins[key]
                samples[key].append(sample(cli, dbs[key], flags, args.workload, raw, expected, measured=True))
    print(json.dumps({"workload": args.workload, "rows": args.rows,
                      "input_bytes": len(raw), "expected": expected,
                      "arena": arena["candidate"], "samples": samples,
                      "medians": {key: {metric: statistics.median(row[metric] for row in rows)
                                        for metric in rows[0]} for key, rows in samples.items()}}, indent=2))


if __name__ == "__main__":
    main()
