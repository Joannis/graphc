"""Time complete CLI processes, including disk lookup, edits and publication."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
from time import perf_counter_ns


def check(value, problem):
    if not value:
        raise RuntimeError(problem)


def trial(options, directory):
    database = directory / "program.sqlite"
    binary = options.bin / "graphc"
    metadata = {"format": 1, "nodes": options.nodes, "shape": options.shape,
                "jobs": options.jobs, "workload": "restart"}

    def process(phase, *args, data=None):
        raw = json.dumps(data) if data else None
        start = perf_counter_ns()
        response = subprocess.run(args, text=True, capture_output=True, input=raw,
                                  stdin=None if raw else subprocess.DEVNULL, check=False)
        elapsed = perf_counter_ns() - start
        check(not response.returncode, response.stderr or response.stdout)
        value = json.loads(response.stdout)
        check(value.get("ok", True), response.stdout)
        row = dict(metadata, phase=phase, elapsed_ns=elapsed,
                   store_bytes=sum(p.stat().st_size for p in directory.iterdir()),
                   snapshot=value["snapshot"])
        for key in ["checked", "obligations", "stats", "staging_stats"]:
            if key in value:
                row[key] = value[key]
        print(json.dumps(row, separators=(",", ":")), flush=True)
        return value

    graph = process("seed", options.bin / "graph-bench", "seed", str(options.nodes),
                    options.shape, directory)
    check(graph["nodes"] == options.nodes, "wrong graph size")
    common = ["--jobs", str(options.jobs)]
    verify = [binary, "verify", database, "--verbose", *common]
    cold = process("cold", *verify)
    check(cold["checked"] == graph["functions"] and cold["obligations"] == 4,
          "incomplete initial coverage")
    warm = process("warm", *verify)
    check(warm["results"] == cold["results"] and not warm["stats"]["query_executions"],
          "restart did work or changed evidence")
    previous = warm
    for i in range(1, options.edits + 1):
        argument = i * 41
        edit = {"id": graph["unit"], "payload": {"subject": graph["subject"],
                "args": [argument], "expected": argument + 1}}
        changed = process("test_edit", binary, "apply", database, *common,
                          "--allow-spec-changes", data={"changes": [
                              {"op": "graph.mutate", "args": edit}]})
        stats = changed["stats"]
        check(stats["query_executions"] == stats["test_executions"] == 1 and
              not changed["staging_stats"]["query_executions"], "unexpected edit work")
        check(changed["checked"] == graph["functions"] and changed["obligations"] == 4,
              "incomplete edit coverage")
        now = process("reopen", *verify)
        check(now["snapshot"] == changed["snapshot"] and
              now["stats"]["query_executions"] == 0, "edit not persisted")
        changed_results = [a["obligation"] for a, b in zip(now["results"], previous["results"])
                           if a != b]
        check(changed_results == [graph["unit"]], "unrelated evidence changed")
        previous = now
    fresh = process("disabled", *verify, "--no-cache")
    check(all(fresh[k] == previous[k] for k in ["snapshot", "checked", "results",
              "diagnostics", "ok", "obligations"]), "fresh results differ")
    check(fresh["stats"]["test_executions"] == 2 and
          not fresh["stats"]["query_reused"] and
          not fresh["stats"].get("type_checks_carried"), "disabled verification reused work")
    print(json.dumps(dict(metadata, matches_disabled=True, phase="complete")), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--shape", default="chain")
    parser.add_argument("--nodes", type=int, default=10000)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--edits", type=int, default=3)
    parser.add_argument("--keep", type=Path, help="save the graph in a new directory")
    args = parser.parse_args()
    if args.edits < 1:
        parser.error("at least one edit is required")
    if args.keep:
        trial(args, args.keep)
    else:
        with tempfile.TemporaryDirectory() as work:
            trial(args, Path(work) / "restart")


if __name__ == "__main__":
    main()
