#!/usr/bin/env python3
"""Measure serial GraphC MCP latency and verified work on a deterministic offline fixture."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import select
import statistics
import subprocess
import sys
import tempfile
from threading import Barrier
import time

from throughput_pipeline_reference import PipelinedClient, self_test

EXAMPLES = Path(__file__).resolve().parents[1] / "examples"
FIXTURE = EXAMPLES / "release.json"
GATE_FIXTURE = EXAMPLES / "sensor.json"
CAPABILITY = "sensors.temperature"
INTERFACE = {"params": ["u32"], "result": "f64"}


def seed(binary, database, changes, policy="tested"):
    result = subprocess.run(
        [binary, "apply", database, "--policy", policy, "--allow-spec-changes"],
        input=json.dumps({"changes": changes}), text=True, capture_output=True, timeout=60,
    )
    if result.returncode:
        raise RuntimeError(result.stderr or result.stdout)
    receipt = json.loads(result.stdout)
    assert receipt["ok"] and receipt["committed"] > 0
    return receipt["committed"]


def tool_params(method, **arguments):
    return {"name": "graph." + method, "arguments": arguments}


def value(reply):
    data = reply["structuredContent"]
    if reply["isError"] or data.get("ok") is False:
        raise RuntimeError(data)
    return data


def call(client, method, **arguments):
    return value(client.rpc("tools/call", tool_params(method, **arguments)))


def wire(client):
    return {
        "requests": client.request_count, "responses": client.response_count,
        "request_bytes": client.request_bytes, "response_bytes": client.response_bytes,
    }


def percentile(samples, fraction):
    return sorted(samples)[math.ceil(len(samples) * fraction) - 1]


def provider(directory):
    request = json.load(sys.stdin)
    assert request == {"name": CAPABILITY, "args": [42]}, request
    (directory / "ready").write_bytes(b"R")
    with (directory / "release").open("rb") as release:
        assert release.read(1) == b"G"
    print(json.dumps({"result": 20.0}))


@contextmanager
def pipe(path):
    os.mkfifo(path, 0o600)
    fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
    try:
        yield fd
    finally:
        os.close(fd)


def measure_latency(tools, work, options, fresh):
    db = work / "gate.sqlite"
    seed(tools / "graphc", db, json.loads(GATE_FIXTURE.read_text())["changes"])
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1", "grants": {CAPABILITY: {
            "interface": INTERFACE, "timeout_ms": 15000, "max_calls": 1,
            "command": [sys.executable, "-B", str(Path(__file__).resolve()), "--provider", str(work)],
        }},
    }))
    command = [tools / "graph-mcp", "--db", db, "--structured-only", "--timeout-ms", "20000",
               "--capabilities", grants]
    if fresh:
        command.append("--no-cache")

    with (pipe(work / "ready") as ready, pipe(work / "release") as release,
          PipelinedClient(command, timeout=25) as client):
        found, = call(client, "search", kind="function", text="fahrenheit")["items"]
        gate = found["id"]

        def gated_query(measured):
            slow = client.request("tools/call", tool_params("execute", id=gate, args=[42], live=True))
            if not select.select([ready], [], [], 12)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("The live provider did not acknowledge the blocking call")
            start = time.perf_counter_ns()
            quick = client.request("tools/call", tool_params("query", id=gate))
            if measured and options.hold_ms:
                time.sleep(options.hold_ms / 1000)
            os.write(release, b"G")
            result = value(client.wait(quick))
            elapsed = time.perf_counter_ns() - start
            assert result["id"] == gate and value(client.wait(slow))["result"] == 68.0
            return elapsed

        if not fresh:
            gated_query(False)
        initial = wire(client)
        samples = [gated_query(True) for _ in range(options.quick_calls)]
        counts = {key: count - initial[key] for key, count in wire(client).items()}
        assert counts["requests"] == counts["responses"] == 2 * len(samples)
        return {"samples": len(samples), "p50_ns": percentile(samples, 0.5),
                "p95_ns": percentile(samples, 0.95), "wire": counts}


def measure_publication(tools, work, options, fresh):
    # This file is the tracked deterministic substitute for an unavailable Wendy slice.
    changes = json.loads(FIXTURE.read_text())["changes"]
    changes += json.loads((EXAMPLES / "release-api.json").read_text())["changes"]
    subject = changes[0]["args"]["id"]
    barrier = Barrier(options.agents, timeout=60)

    def author(i):
        db = work / f"agent-{i}.sqlite"
        head = seed(tools / "graphc", db, changes, policy="release")
        args = [tools / "graph-mcp", "--db", db, "--structured-only", "--policy", "release"]
        if fresh:
            args.append("--no-cache")
        with PipelinedClient(args, timeout=25) as client:
            if not fresh:
                assert call(client, "verify")["obligations"] > 0
            initial = wire(client)
            barrier.wait()
            started = time.perf_counter_ns()
            durations = []
            for n in range(options.commit_runs):
                begin = time.perf_counter_ns()
                tx = call(client, "begin")["tx"]
                edit = {"op": "graph.add_test", "args": {"subject": subject, "args": [100 + n], "expected": 101 + n}}
                preview = call(client, "preview", tx=tx, changes=[edit])
                staged = call(client, "stage_review", tx=tx, review=preview["review"])
                assert staged["staged"] and staged["snapshot"] == preview["snapshot"]
                assert call(client, "verify", tx=tx)["obligations"] > 0
                committed = call(client, "commit", tx=tx)
                assert committed["committed"] > head and committed["snapshot"] == staged["snapshot"]
                head = committed["committed"]
                durations.append(time.perf_counter_ns() - begin)
            finished = time.perf_counter_ns()
            counts = {key: count - initial[key] for key, count in wire(client).items()}
            assert counts["requests"] == counts["responses"] == 5 * len(durations)
            return started, finished, durations, counts

    with ThreadPoolExecutor(max_workers=options.agents) as pool:
        results = list(pool.map(author, range(options.agents)))
    elapsed = max(r[1] for r in results) - min(r[0] for r in results)
    samples = [ns for _, _, durations, _ in results for ns in durations]
    counts = {key: sum(r[3][key] for r in results) for key in results[0][3]}
    return {"agents": options.agents, "verified_changes": len(samples),
            "wall_ns": elapsed, "p50_commit_ns": statistics.median(samples),
            "verified_changes_per_minute": len(samples) * 60e9 / elapsed, "wire": counts}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--quick-calls", type=int, default=10)
    parser.add_argument("--commit-runs", type=int, default=5)
    parser.add_argument("--agents", type=int, default=2)
    parser.add_argument("--hold-ms", type=float, default=10)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--provider", type=Path, help=argparse.SUPPRESS)
    options = parser.parse_args()
    if options.provider:
        provider(options.provider)
        return
    if options.self_test:
        self_test()
        return
    if min(options.runs, options.quick_calls, options.commit_runs) < 1 or not 2 <= options.agents <= 16:
        parser.error("Use positive sample counts and 2–16 independent agents")
    if not 0 <= options.hold_ms <= 1000:
        parser.error("hold-ms must be between 0 and 1000")
    tools = options.bin.resolve()
    for executable in ("graphc", "graph-mcp", "graph-runner"):
        if not (tools / executable).is_file():
            parser.error(f"Missing matched binary: {tools / executable}")
    version = json.loads(subprocess.check_output([tools / "graphc", "version"], text=True, timeout=10))
    for run in range(1, options.runs + 1):
        for fresh in (False, True):
            with tempfile.TemporaryDirectory(prefix="graphc-throughput-") as directory:
                work = Path(directory)
                print(json.dumps({
                    "run": run, "cache": "fresh" if fresh else "warm",
                    "fixture": "examples/release.json + release-api.json (deterministic offline Wendy substitute)",
                    "latency_fixture": "examples/sensor.json with a local FIFO provider",
                    "compiler": version, "gate_hold_ms": options.hold_ms,
                    "quick": measure_latency(tools, work, options, fresh),
                    "publication": measure_publication(tools, work, options, fresh),
                }), flush=True)


if __name__ == "__main__":
    main()
