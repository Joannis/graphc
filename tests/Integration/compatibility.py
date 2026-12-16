"""Exercise a signed release handoff between two locally installed compiler builds."""
import argparse
from collections import Counter
import json
from pathlib import Path
import subprocess
import sys
import tempfile


stages = {
    "function": ("type_check", "mlir", "llvm_ir", "compile", "reproduce"),
    "contract": ("verify_contract",),
    "test": ("run_test",),
}
queries = sorted(stage for group in stages.values() for stage in group)
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("producer", type=Path)
parser.add_argument("consumer", type=Path)
parser.add_argument("--expect-reused", nargs="*", choices=queries,
                    help="Check the exact stages fully reused on both units. Omit to observe.")
args = parser.parse_args()


def run(*words, params=None):
    data = "" if params is None else json.dumps(params)
    return subprocess.run(words, check=True, input=data, text=True,
                          stdout=subprocess.PIPE, timeout=60).stdout


def consume(*words, **kwargs):
    return json.loads(run(args.consumer, *words, **kwargs))


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "new.sqlite"
    transfer = Path(work) / "exchange"
    pins = dict(line.split("=", 1) for line in
                run(sys.executable, Path(__file__).with_name("handoff.py"),
                    "produce", args.producer, transfer).splitlines())
    receipt = consume("cache", "import", db, transfer / "cas", pins["manifest"],
                      "--trust", pins["worker"])
    assert receipt["inserted"] == 14
    checked = consume("snapshot", "import", db, transfer / "program.gcs",
                      "--expect", pins["archive"], "--policy", "release", "--verbose", "--jobs", "4")
    assert checked["ok"] and checked["snapshot"] == receipt["source_snapshot"]
    observed = checked["stats"]["queries"]
    counts = {name: {key: observed[name][key] for key in ("executed", "reused")} for name in queries}

    # Validate the origin of each individual record independently of the aggregate counters.
    origins = {name: Counter() for name in queries}
    for kind, group in stages.items():
        nodes = consume("call", db, "graph.search", params={"kind": kind})["items"]
        assert len(nodes) == 2
        for node in nodes:
            for name in group:
                record = consume("call", db, "graph.explain", params={"id": node["id"], "query": name})
                assert record["cache_status"] == "current", record
                if record["origin"] == "worker":
                    assert record["worker"] == pins["worker"]
                else:
                    assert record["origin"] == "local"
                origins[name][record["origin"]] += 1
    for name in queries:
        assert counts[name] == {"executed": origins[name]["local"], "reused": origins[name]["worker"]}
        if args.expect_reused is not None:
            expected = 2 if name in args.expect_reused else 0
            assert counts[name]["reused"] == expected, (name, counts[name], expected)

    warm = consume("build", db, "--policy", "release")
    assert warm["stats"]["query_executions"] == 0 and warm["stats"]["query_reused"] == 14
    independent = consume("build", db, "--policy", "release", "--no-cache")
    assert independent["stats"]["query_reused"] == 0
    assert independent["artifact"] == warm["artifact"]
    twice = consume("call", db, "graph.search", params={"kind": "function", "text": "twice"})
    result = consume("call", db, "graph.execute", params={"id": twice["items"][0]["id"], "args": [40]})
    assert result["result"] == 42 and result["stats"]["compilation_executions"] == 0
    print(json.dumps({"snapshot": checked["snapshot"], "stages": counts, "repeated": warm["stats"],
                      "object_set": warm["artifact"], "matches_disabled": True, "result": result["result"]}))
