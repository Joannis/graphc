"""Time an implementation editor's first batch after whole-program verification."""

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from time import perf_counter_ns

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import Client


def run(binary, count, shape, trials):
    with tempfile.TemporaryDirectory() as work:
        directory = Path(work) / "sample"
        seed = json.loads(
            subprocess.check_output(
                [binary / "graph-bench", "seed", str(count), shape, directory], timeout=300
            )
        )
        db = directory / "program.sqlite"
        server = binary / "graph-mcp"
        with Client(server, db, "--structured-only", "--jobs", "3") as agent:
            head = agent.call("history")["head"]
            cold = agent.call("verify")
            assert cold["ok"] and cold["checked"] == seed["functions"]
            assert cold["snapshot"] == seed["snapshot"]
        for trial in range(trials):
            # Neither process has a cached check of this particular body.
            edit = {"id": seed["subject"], "body": ["add", ["arg", 0], trial + 3]}
            changes = [{"op": "graph.mutate", "args": edit}]
            modes = ("disabled", "indexed") if trial % 2 == 0 else ("indexed", "disabled")
            expected = None
            for mode in modes:
                options = ["--no-cache"] if mode == "disabled" else []
                with Client(server, db, "--structured-only", *options) as agent:
                    tx = agent.call("begin")["tx"]
                    start = perf_counter_ns()
                    report = agent.call("batch", tx=tx, changes=changes)
                    elapsed = perf_counter_ns() - start
                    stats = report.pop("staging_stats")
                    assert stats["query_executions"] == 1
                    assert stats["compilation_executions"] == stats["test_executions"] == 0
                    assert expected is None or expected == report
                    expected = report
                    agent.call("abort", tx=tx)
                    assert agent.call("history")["head"] == head
                    print(
                        json.dumps(
                            {
                                "format": 1,
                                "workload": "guards",
                                "shape": shape,
                                "nodes": count,
                                "trial": trial + 1,
                                "mode": mode,
                                "elapsed_ns": elapsed,
                                "snapshot": report["snapshot"],
                                "queries": stats["query_executions"],
                            }
                        ),
                        flush=True,
                    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--nodes", type=int, default=100_000)
    parser.add_argument("--trials", type=int, default=5)
    parser.add_argument(
        "--shape", nargs="+", choices=("chain", "fanout"), default=["chain", "fanout"]
    )
    args = parser.parse_args()
    if not 1024 <= args.nodes <= 1_000_000 or not 1 <= args.trials <= 100:
        parser.error("use 1,024 to 1,000,000 nodes and 1 to 100 trials")
    for shape in args.shape:
        run(args.bin, args.nodes, shape, args.trials)


if __name__ == "__main__":
    main()
