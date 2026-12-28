#!/usr/bin/env python3
"""Measure verification stages, invalidation and repeated native exports on a local fixture."""

import argparse
import json
from pathlib import Path
import platform
import resource
import statistics
import subprocess
import sys
import tempfile
import time

from throughput import FIXTURE, PipelinedClient, call, percentile


COUNTERS = ("test_executions", "test_reused", "jit_links", "query_executions", "query_reused",
            "compilation_executions", "solver_checks")


def command(bin_dir, *args, data=None):
    reply = subprocess.run([bin_dir / "graphc", *args], input=data, text=True, capture_output=True,
                           check=True, timeout=60)
    return json.loads(reply.stdout)


def rss_bytes(pid):
    value = subprocess.check_output(["ps", "-o", "rss=", "-p", str(pid)], text=True, timeout=5)
    return int(value) * 1024


def measure(work, bin_dir):
    db = work / "benchmark.sqlite"
    raw = FIXTURE.read_text()
    subject = json.loads(raw)["changes"][0]["args"]["id"]
    created = command(bin_dir, "apply", db, "--policy", "release", "--no-cache",
                      "--no-mutation-testing", data=raw)
    commit, revision = created["committed"], created["snapshot"]
    samples = {}

    def timed(label, operation):
        start = time.perf_counter_ns()
        report = operation()
        sample = {"ms": (time.perf_counter_ns() - start) / 1e6}
        sample.update((key, report["stats"][key]) for key in COUNTERS if key in report["stats"])
        for field in ("link_executions", "archive_executions", "archive_reused", "status", "bytes"):
            if field in report:
                sample[field] = report[field]
        samples[label] = sample
        return report

    launch = [bin_dir / "graph-mcp", "--db", db, "--structured-only", "--policy", "release",
              "--no-mutation-testing"]
    with PipelinedClient(launch, timeout=35) as client:
        names = {tool["name"] for tool in client.rpc("tools/list", {})["tools"]}
        initial_rss = rss_bytes(client.process.pid)
        cold = timed("cold", lambda: call(client, "verify", snapshot=commit, verbose=True))
        warm = timed("unchanged", lambda: call(client, "verify", snapshot=commit, verbose=True))
        assert cold["results"] == warm["results"], (cold, warm)
        assert cold["stats"]["test_executions"] == cold["stats"]["jit_links"] == 2
        assert warm["stats"]["test_executions"] == warm["stats"]["jit_links"] == 0
        if "graph.verify_stage" in names:
            timed("structural_warm", lambda: call(client, "verify_stage", stage="structural",
                                                 snapshot=commit, revision=revision, id=subject, run=True))
            timed("integration_warm", lambda: call(client, "verify_stage", stage="integration",
                                             snapshot=commit, revision=revision, run=True))
            timed("release_warm", lambda: call(client, "verify_stage", stage="release",
                                         snapshot=commit, revision=revision, run=True))
        tx = call(client, "begin")["tx"]
        changed = call(client, "batch", tx=tx, changes=[{"op": "graph.mutate", "args": {
            "id": subject, "body": ["sub", ["arg", 0], -1]}}])
        timed("implementation_edit", lambda: call(client, "verify", tx=tx, verbose=True))
        if "graph.verify_stage" in names:
            timed("affected_edit_warm", lambda: call(client, "verify_stage", stage="affected", tx=tx,
                                                    revision=changed["snapshot"], id=subject, run=True))
        call(client, "add_test", tx=tx, subject=subject, args=[50], expected=51)
        extra = timed("added_test", lambda: call(client, "verify", tx=tx, verbose=True))
        assert extra["stats"]["test_executions"] == 1, extra
        call(client, "abort", tx=tx)
        final_rss = rss_bytes(client.process.pid)

    with PipelinedClient([*launch, "--no-cache"], timeout=35) as client:
        fresh = timed("fresh", lambda: call(client, "verify", snapshot=commit, verbose=True))
        assert fresh["results"] == cold["results"], (fresh, cold)
        assert fresh["stats"]["test_executions"] == 2 and fresh["stats"]["test_reused"] == 0
        if "graph.verify_stage" in names:
            timed("structural_fresh", lambda: call(client, "verify_stage", stage="structural",
                                                  snapshot=commit, revision=revision, id=subject, run=True))
            timed("affected_fresh", lambda: call(client, "verify_stage", stage="affected",
                                                snapshot=commit, revision=revision, id=subject, run=True))

    def native(name):
        return command(bin_dir, "build", db, "--root", subject, "--policy", "release",
                       "--exe", work / name)

    first = timed("native_export", lambda: native("first"))
    repeat = timed("native_export_repeat", lambda: native("repeat"))
    assert first["artifact"] == repeat["artifact"]
    assert first["executable"] == repeat["executable"]

    def library(name):
        return command(bin_dir, "build", db, "--root", subject, "--policy", "release",
                       "--library", work / name)

    archive = timed("static_archive", lambda: library("archive"))
    repeated = timed("static_archive_repeat", lambda: library("repeated"))
    assert archive["archive_digest"] == repeated["archive_digest"]
    return samples, {"initial": initial_rss, "warmed": final_rss}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--samples", type=int, default=5)
    opts = parser.parse_args()
    if opts.samples < 1:
        parser.error("--samples must be positive")
    samples = []
    idle_rss = []
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    wall = time.perf_counter_ns()
    for _ in range(opts.samples):
        with tempfile.TemporaryDirectory(prefix="graphc-verification-benchmark-") as directory:
            observed, rss = measure(Path(directory), opts.bin.resolve())
            samples.append(observed)
            idle_rss.append(rss)
    elapsed = (time.perf_counter_ns() - wall) / 1e6
    end_usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = end_usage.ru_utime + end_usage.ru_stime - usage.ru_utime - usage.ru_stime
    summary = {}
    for label in samples[0]:
        times = [sample[label]["ms"] for sample in samples]
        summary[label] = {"n": len(times), "p50_ms": statistics.median(times),
                          "p95_ms": percentile(times, 0.95)}
    print(json.dumps({"machine": platform.machine(), "system": platform.platform(),
                      "child_cpu_seconds": cpu, "wall_ms": elapsed,
                      "child_maxrss_bytes": end_usage.ru_maxrss * (1 if sys.platform == "darwin" else 1024),
                      "idle_mcp_rss_bytes": idle_rss,
                      "binary_sizes": {name: (opts.bin / name).stat().st_size
                                       for name in ("graphc", "graph-mcp", "graph-runner")},
                      "summary": summary, "raw": samples}, sort_keys=True))


if __name__ == "__main__":
    main()
