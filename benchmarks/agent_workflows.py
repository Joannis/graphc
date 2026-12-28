"""Compare verified GraphC authoring and native Base64 runs on one machine.

The generated conformance cases are independent of any historical archive.
Pass --rust with a locally built compatible stdin/stdout reference if available.
"""
import argparse
import base64
import hashlib
import json
import os
import platform
import random
import resource
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "examples"))
from agent import Client
from base64_filter import MAIN, SOLVER, changes

LENGTHS = (0, 1, 2, 3, 4, 5, 15, 16, 17, 255, 256, 4097)
LIMIT = 16 * 1024 * 1024 // 4 * 3

def emit(**row):
    print(json.dumps(row, separators=(",", ":")), flush=True)

def measured(argv, data=None, status=0):
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.perf_counter_ns()
    run = subprocess.run(["/usr/bin/time", "-lp" if sys.platform == "darwin" else "-v",
                          *map(str, argv)], input=data, capture_output=True, timeout=180)
    elapsed = time.perf_counter_ns() - start
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    assert run.returncode == status, (argv, run.returncode, run.stderr[-2500:])
    rss = next(line for line in run.stderr.decode(errors="replace").splitlines()
               if "maximum resident set size" in line.lower())
    if sys.platform == "darwin":
        rss_bytes = int(rss.split()[0])
    else:
        rss_bytes = int(rss.split(":")[1]) * 1024
    return run.stdout, {
        "wall_ns": elapsed, "cpu_user_seconds": after.ru_utime - before.ru_utime,
        "cpu_system_seconds": after.ru_stime - before.ru_stime,
        "max_child_rss_bytes": rss_bytes,
    }

def sample_tree(pid, stop, samples):
    # Sampling the descendant tree avoids treating the highest single-process
    # RSS from time(1) as aggregate memory. Short peaks can fall between polls.
    while not stop.is_set():
        rows = subprocess.check_output(["ps", "-axo", "pid=,ppid=,rss="], text=True)
        children = {}
        usage = {}
        for row in rows.splitlines():
            child, parent, rss = map(int, row.split())
            children.setdefault(parent, []).append(child)
            usage[child] = rss
        discovered = [pid]
        for process in discovered:
            discovered.extend(children.get(process, []))
        if pid in usage:
            samples.append(sum(usage[process] for process in discovered) * 1024)
        stop.wait(0.02)

def build_sample(binary, work, case):
    cli, mcp = binary / "graphc", binary / "graph-mcp"
    flags = ["-O2", *SOLVER, "--policy", "release", "--no-mutation-testing"]
    db = work / "graph.sqlite"
    out = work / "encode"
    def publish(client):
        call = client.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=list(changes()))
        return call("commit", tx=tx)
    samples = []
    stop = threading.Event()
    sampler = None
    with Client(mcp, db, "--structured-only", "--allow-spec-changes", *flags) as client:
        if os.environ.get("GRAPHC_SAMPLE_AGGREGATE_RSS") == "1":
            sampler = threading.Thread(target=sample_tree, args=(client.process.pid, stop, samples),
                                       daemon=True)
            sampler.start()
        start = time.perf_counter_ns()
        cold = publish(client)
        cold_ns = time.perf_counter_ns() - start
        begin = time.perf_counter_ns()
        warm = client.call("verify")
        warm_ns = time.perf_counter_ns() - begin
        assert warm["ok"] and not warm["stats"]["test_executions"]
        edited = client.call("begin")
        node = client.call("query", id=MAIN, fields=["body"])
        trial = time.perf_counter_ns()
        client.call("mutate", tx=edited["tx"], id=MAIN, if_revision=node["revision"],
                    body=["add", node["body"], 0])
        body = client.call("verify", tx=edited["tx"])
        body_ns = time.perf_counter_ns() - trial
        client.call("abort", tx=edited["tx"])
        trial = time.perf_counter_ns()
        tx = client.call("begin")["tx"]
        client.call("add_test", tx=tx, subject=MAIN, args=[], input="GraphC",
                    expected=8, expected_output="R3JhcGhD")
        extra = client.call("verify", tx=tx)
        extra_ns = time.perf_counter_ns() - trial
        client.call("abort", tx=tx)
        start = time.perf_counter_ns()
        client.call("branch", snapshot=cold["committed"], name="measure")
        fork = client.call("begin", branch="measure")["tx"]
        client.call("add_test", tx=fork, subject=MAIN, args=[], input="branch",
                    expected=8, expected_output="YnJhbmNo")
        fork_head = client.call("commit", tx=fork)
        merge = client.call("begin")["tx"]
        client.call("merge", tx=merge, source="measure", if_source=fork_head["committed"])
        merged = client.call("verify", tx=merge)
        merge_ns = time.perf_counter_ns() - start
        client.call("abort", tx=merge)
    if sampler:
        stop.set()
        sampler.join()
        assert samples, "could not sample the authoring process tree"
        emit(sample=case, phase="authoring_aggregate_rss", poll_interval_ms=20,
             peak_bytes=max(samples), observations_bytes=samples)
    for name, elapsed, result in [
        ("cold_commit", cold_ns, cold), ("unchanged", warm_ns, warm),
        ("implementation_edit", body_ns, body), ("added_test", extra_ns, extra),
        ("merge", merge_ns, merged),
    ]:
        emit(sample=case, phase=name, wall_ns=elapsed, stats=result["stats"],
             obligations=result["obligations"])
    native, timings = measured([cli, "build", db, *flags, "--exe", out])
    build = json.loads(native)
    assert build["ok"]
    size = out.stat().st_size
    subprocess.run(["strip", "-x", out] if sys.platform == "darwin" else ["strip", out],
                   check=True)
    emit(sample=case, phase="native_export", **timings, binary_bytes=size,
         stripped_bytes=out.stat().st_size, stats=build["stats"])
    return out

def conformance(programs, sample):
    rng = random.Random(901)
    cases = [b""]
    for index, length in enumerate(LENGTHS[1:]):
        unique = set()
        count = 36 if index < 10 else 35
        while len(unique) < count:
            unique.add(rng.randbytes(length))
        cases.extend(sorted(unique))
    assert len(cases) == len(set(cases)) == 396
    for name, binary in programs:
        start = time.perf_counter_ns()
        for data in cases:
            result = subprocess.run([binary], input=data, capture_output=True, timeout=30)
            assert result.returncode == 0 and result.stdout == base64.b64encode(data), (name, data)
        emit(sample=sample, phase="conformance", implementation=name, cases=len(cases),
             wall_ns=time.perf_counter_ns()-start)
    large = b"\0" * (LIMIT + 1)
    for name, binary in programs:
        result = subprocess.run([binary], input=large, capture_output=True, timeout=30)
        assert result.returncode and not result.stdout
        emit(sample=sample, phase="negative_oversize", implementation=name,
             status=result.returncode, bytes=len(large))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", default=Path("build/dev"), type=Path)
    parser.add_argument("--rust", type=Path)
    parser.add_argument("--samples", default=3, type=int)
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("--samples must be positive")
    checksum = hashlib.sha256((args.bin / "graphc").read_bytes()).hexdigest()
    emit(phase="environment", machine=platform.machine(), platform=platform.platform(),
         cpus=os.cpu_count(), cli_sha256=checksum, samples=args.samples,
         rust_binary_bytes=args.rust.stat().st_size if args.rust else None)
    profile = {}
    for case in range(args.samples):
        with tempfile.TemporaryDirectory() as root:
            binary = build_sample(args.bin.resolve(), Path(root), case)
            programs = [("graphc", binary)]
            if args.rust:
                programs.append(("rust", args.rust.resolve()))
            if case == 0:
                conformance(programs, case)
            payload = random.Random(301).randbytes(8 * 1024 * 1024)
            for name, program in programs:
                stdout, timing = measured([program], payload)
                assert stdout == base64.b64encode(payload)
                profile.setdefault(name, []).append(timing["wall_ns"])
                emit(sample=case, phase="native_throughput", implementation=name,
                     input_bytes=len(payload), **timing)
    for name, values in profile.items():
        emit(phase="summary", implementation=name, samples=len(values),
             median_ns=statistics.median(values), p95_ns=sorted(values)[(95 * len(values)-1)//100])

if __name__ == "__main__":
    main()
