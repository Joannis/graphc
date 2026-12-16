"""Measure stale-query inspection after many versions of one function."""

import argparse
import json
import sys
import tempfile
from pathlib import Path
from time import perf_counter_ns

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import ARG, Client, function

SUBJECT = "66000000-0000-4000-8000-000000000001"
NEXT = ["add", ARG, -1]
CHANGE = {"op": "graph.mutate", "args": {"id": SUBJECT, "body": NEXT}}


def seed(server, db, versions):
    # Keep each stdio session within the call rate limit even on fast hosts.
    for start in range(0, versions, 48):
        with Client(server, db, "--structured-only") as client:
            call = client.call
            for i in range(start, min(start + 48, versions)):
                tx = call("begin")["tx"]
                body = ["add", ARG, i + 1]
                if not i:
                    call("create", tx=tx, id=SUBJECT, kind="function", payload=function(body))
                else:
                    call("mutate", tx=tx, id=SUBJECT, body=body)
                built = call("compile", tx=tx, id=SUBJECT)
                assert built["stats"]["compilation_executions"] == 1
                call("commit", tx=tx)


def measure(server, db, versions, label, trials):
    with Client(server, db, "--structured-only") as agent:
        call = agent.call
        assert call("explain", id=SUBJECT)["cache_status"] == "current"
        start = call("begin")["tx"]
        call("batch", tx=start, changes=[CHANGE])
        for trial in range(trials):
            t0 = perf_counter_ns()
            plan = call("preview", changes=[CHANGE])
            t1 = perf_counter_ns()
            stale = call("explain", tx=start, id=SUBJECT)
            t2 = perf_counter_ns()
            assert stale["snapshot"] == plan["snapshot"] and stale["cache_status"] == "stale"
            assert plan["impact"]["objects"]["stale"] == plan["impact"]["compile_candidates"] == 1
            stats = stale.pop("stats")
            assert stats["query_executions"] == 0
            if label == "candidate":
                assert stats["cache_validations"] <= 4 * versions + 1, stats
            print(
                json.dumps(
                    {
                        "format": 1,
                        "workload": "history",
                        "versions": versions,
                        "build": label,
                        "trial": trial + 1,
                        "snapshot": stale["snapshot"],
                        "validations": stats["cache_validations"],
                        "preview_ns": t1 - t0,
                        "explain_ns": t2 - t1,
                    }
                ),
                flush=True,
            )
            plan.pop("staging_stats")
            yield plan, stale
        call("abort", tx=start)


def compare_fresh(server, db):
    with (
        Client(server, db, "--structured-only") as warm,
        Client(server, db, "--structured-only", "--no-cache") as fresh,
    ):
        outputs = []
        for agent in (warm, fresh):
            call = agent.call
            tx = call("begin")["tx"]
            call("batch", tx=tx, changes=[CHANGE])
            built = call("compile", tx=tx, id=SUBJECT)
            assert built["stats"]["compilation_executions"] == 1
            assert call("execute", tx=tx, id=SUBJECT, args=[43])["result"] == 42
            outputs.append(built["items"])
            call("abort", tx=tx)
        assert outputs[0] == outputs[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--versions", type=int, nargs="+", default=[8, 16, 32, 64])
    parser.add_argument("--trials", type=int, default=3)
    args = parser.parse_args()
    if not 1 <= args.trials <= 100 or min(args.versions) < 1:
        parser.error("use positive version counts and 1..100 trials")
    server = args.bin / "graph-mcp"
    for size in args.versions:
        with tempfile.TemporaryDirectory() as work:
            db = Path(work) / "history.sqlite"
            seed(server, db, size)
            expected = None
            if args.reference:
                reference = args.reference / "graph-mcp"
                records = list(measure(reference, db, size, "reference", args.trials))
                expected = records[0]
                assert all(row == expected for row in records)
            for record in measure(server, db, size, "candidate", args.trials):
                if expected is None:
                    expected = record
                assert record == expected
            compare_fresh(server, db)


if __name__ == "__main__":
    main()
