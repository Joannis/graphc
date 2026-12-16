"""Measure fresh-process validation and signed export of binary test fixtures."""

import argparse
import json
import random
import sys
import tempfile
import zlib
from pathlib import Path
from time import perf_counter_ns

from measure import measure

examples = Path(__file__).resolve().parents[1] / "examples"
sys.path.insert(0, str(examples))
from agent import Client


def benchmark(directory, root, count, size, trials):
    program = json.loads((examples / "adler32.json").read_text())
    fn = program["changes"][0]["args"]["id"]
    db = root / "input.sqlite"
    cli = directory / "graphc"
    options = ["-O2", "--policy", "tested", "--timeout-ms", "30000"]
    metadata = {
        "format": 1,
        "workload": "binary-fixtures",
        "fixtures": count,
        "fixture_bytes": size,
    }

    def log(phase, metrics, **extra):
        print(json.dumps({**metadata, "phase": phase, **metrics, **extra}), flush=True)

    def uuid(n):
        return f"60000000-0000-4000-8000-{n:012d}"

    start = perf_counter_ns()
    with Client(directory / "graph-mcp", db, "--structured-only", *options) as agent:
        tx = agent.call("begin")["tx"]
        agent.call("batch", tx=tx, **program)
        for i in range(count):
            data = random.Random(i).randbytes(size)
            fixture = agent.call("fixture", tx=tx, id=uuid(2 * i), input_digest=agent.upload(data))
            agent.call(
                "add_test",
                tx=tx,
                subject=fn,
                id=uuid(2 * i + 1),
                args=[],
                expected=zlib.adler32(data),
                input=fixture["reference"],
            )
        commit = agent.call("commit", tx=tx)
    if commit["stats"]["test_executions"] != count + 3:
        raise RuntimeError("seed did not run every test")
    metadata.update(snapshot=commit["snapshot"])
    log("seed", {"elapsed_ns": perf_counter_ns() - start}, db_bytes=db.stat().st_size)
    key = root / "worker.gckey"
    measure(cli, "cache", "keygen", key)
    expected = None
    for i in range(trials):
        verified, timing = measure(cli, "verify", db, "--verbose", *options)
        if (
            not verified["ok"]
            or verified["snapshot"] != metadata["snapshot"]
            or verified["stats"]["query_executions"]
        ):
            raise RuntimeError("a warm verification executed work or failed")
        if expected is not None and expected != verified["results"]:
            raise RuntimeError("warm verification disagreed with the prior results")
        expected = verified["results"]
        log("verify", timing, trial=i, queries=verified["stats"]["query_executions"])
        evidence, timing = measure(
            cli, "call", db, "graph.evidence", *options, args={"id": fn, "limit": 100}
        )
        if evidence["total"] != count + 4 or any(
            row["status"] not in ("passed", "proven") for row in evidence["items"]
        ):
            raise RuntimeError("missing cached evidence")
        log("evidence", timing, trial=i, observations=evidence["total"])
        export, timing = measure(
            cli, "cache", "export", db, root / f"cas-{i}", "--sign", key, *options
        )
        if (
            export["snapshot"] != metadata["snapshot"]
            or export["stats"]["query_executions"]
            or export["records"] != 8 + 2 * count
        ):
            raise RuntimeError("export disagreed with the selected graph")
        log("export", timing, trial=i, records=export["records"], bytes=export["bytes"])
    fresh, timing = measure(cli, "verify", db, "--verbose", "--no-cache", *options)
    if fresh["results"] != expected or fresh["stats"]["test_executions"] != count + 3:
        raise RuntimeError("did not match an independent fresh verification")
    log("fresh", timing, agrees_with_fresh=True, tests=fresh["stats"]["test_executions"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--count", type=int, default=4)
    parser.add_argument("--bytes", type=int, default=16 * 1024**2)
    parser.add_argument("--trials", type=int, default=3)
    args = parser.parse_args()
    if (
        not 1 <= args.count <= 96
        or not 1 <= args.bytes <= 16 * 1024**2
        or not 1 <= args.trials <= 32
    ):
        parser.error("use 1–96 fixtures of 1–16777216 bytes and 1–32 trials")
    with tempfile.TemporaryDirectory() as work:
        benchmark(args.bin, Path(work), args.count, args.bytes, args.trials)


if __name__ == "__main__":
    main()
