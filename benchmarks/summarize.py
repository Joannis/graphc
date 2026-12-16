#!/usr/bin/env python3
"""Check GraphC benchmark JSON Lines and render comparable groups as Markdown."""
import argparse
import json
from collections import defaultdict
from pathlib import Path
from statistics import median


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def read(path):
    rows = [json.loads(line) for line in path.read_text().splitlines()]
    require(rows and all(r["format"] == 1 for r in rows), "expected format 1 rows")
    require(len({r.get("target") for r in rows}) == 1, "mixed targets")
    require(len({r["workload"] for r in rows}) == 1, "mixed workloads")
    return rows


def table(title, header, rows):
    print(f"## {title}\n")
    print("| " + " | ".join(header) + " |")
    print("|" + " --- |" * len(header))
    for row in rows:
        require(len(row) == len(header), "unexpected number of columns")
        print("| " + " | ".join(map(str, row)) + " |")
    print()


def trials(rows):
    groups = defaultdict(list)
    snapshots = {}
    require(len(rows) % 5 == 0, "incomplete trial")
    for start in range(0, len(rows), 5):
        trial = rows[start:start + 5]
        cold, warm, *_ = trial
        key = (cold["nodes"], cold["shape"], cold["jobs"])
        edit = "high_fanout" if key[1] == "fanout" else "leaf"
        phases = ["cold", "warm", edit, "contract_preserving", "test_only"]
        require([r["phase"] for r in trial] == phases, "unexpected phase order")
        require(cold["snapshot"] == warm["snapshot"], "warm snapshot changed")
        # The program for a given size and topology must be stable across
        # repetitions and worker counts, including the edited snapshots.
        views = [r["snapshot"] for r in trial]
        require(snapshots.setdefault(key[:2], views) == views, "mixed snapshots")
        for r in trial:
            require((r["nodes"], r["shape"], r["jobs"]) == key, "mixed trial")
            if r["workload"] in ("pipeline", "evidence"):
                require(r["matches_disabled"] is True, "cache-disabled mismatch")
                if r["phase"] == "warm":
                    require(all(count(r, field) == 0 for field in
                                ("query_executions", "compilation_executions", "test_executions",
                                 "verification_executions", "solver_checks", "jit_links")),
                            "warm pass executed work")
                    require(r["lookup_count"] == r["functions"], "missing lookups")
                else:
                    require(all(r["disabled"][stage][field] == 0
                                for stage in ("compile", "verify")
                                for field in ("query_reused", "memory_hits", "cache_validations")),
                            "disabled reuse")
        groups[key].append(trial)
    return dict(sorted(groups.items()))


def count(row, key):
    return sum(row["incremental"][stage][key] for stage in ("compile", "verify"))


def elapsed(row, mode="incremental"):
    return row[mode]["compile_ns"] + row[mode]["verify_ns"]


def mid(runs, measure, divisor=1e6, digits=2):
    return f"{median(measure(r) for r in runs) / divisor:,.{digits}f}"


def sizes(runs):
    return [mid(runs, lambda t, field=field: t[-1][field], 2**20, 1)
            for field in ("store_bytes", "peak_rss_bytes")]


def phases(groups):
    labels = {"cold": "Cold", "warm": "Warm", "leaf": "Leaf", "high_fanout": "High fan-out",
              "contract_preserving": "Equivalent", "test_only": "Test only"}
    for (n, shape, jobs), runs in groups.items():
        rows = []
        for records in zip(*runs, strict=True):
            phase = records[0]["phase"]
            warm = phase == "warm"
            work = {(count(r, "query_executions"), count(r, "query_reused")) for r in records}
            require(len(work) == 1, "counts differ across repeated trials")
            executed, reused = work.pop()
            rows.append([labels[phase],
                         "—" if warm else mid(records, lambda r: r["write_ns"], 1e9),
                         mid(records, lambda r: r["load_ns"], 1e9),
                         mid(records, lambda r: r["incremental"]["compile_ns"], 1e9),
                         mid(records, lambda r: r["incremental"]["verify_ns"], 1e9),
                         mid(records, elapsed, 1e9),
                         "—" if warm else mid(records, lambda r: elapsed(r, "disabled"), 1e9),
                         f"{executed:,}", f"{reused:,}"])
        table(f"{shape}, {n:,} nodes, {jobs} jobs, seconds (n={len(runs)})",
              ["Phase", "Write", "Load", "C", "V", "C+V", "Disabled C+V", "Executed", "Reused"],
              rows)


def pipeline(groups, scaling):
    builds, changes, counters = [], [], {}
    for key, runs in groups.items():
        phases = [mid(runs, lambda t, i=i, stage=stage: t[i]["incremental"][stage + "_ns"])
                  for stage in ("compile", "verify") for i in (0, 1)]
        lookup = mid(runs, lambda t: t[1]["lookup_ns"] / t[1]["lookup_count"], 1e3)
        if scaling:
            cold = [t[0]["incremental"]["compile_ns"] / 1e6 for t in runs]
            builds.append([*key, len(runs), *phases, lookup,
                           f"{min(cold):,.2f}–{max(cold):,.2f}"])
            continue
        builds.append([*key, *phases, mid(runs, lambda t: elapsed(t[0], "disabled")),
                       lookup, *sizes(runs)])
        edits = [mid(runs, lambda t, i=i: t[i]["write_ns"] + t[i]["load_ns"] + elapsed(t[i]))
                 for i in (2, 3, 4)]
        changes.append([*key, *edits, mid(runs, lambda t: t[2]["write_ns"]),
                        mid(runs, lambda t: t[2]["load_ns"])])
        for trial in runs:
            counts = tuple((count(row, "query_executions"), count(row, "query_reused"))
                           for row in trial)
            require(counts == counters.setdefault(key[0], counts),
                    "counts differ across equal sizes, inspect raw groups separately")
    base = ["Nodes", "Shape", "Jobs"]
    timings = ["Cold C ms", "Warm C ms", "Cold V ms", "Warm V ms"]
    if scaling:
        table("Parallel scaling", base + ["Runs"] + timings + ["Lookup µs", "Cold C range ms"],
              builds)
        return
    table("Compilation and verification", base + timings +
          ["Disabled C+V ms", "Lookup µs", "Store MiB", "Peak MiB"], builds)
    table("Elapsed time after an edit", base +
          ["Leaf ms", "Equivalent ms", "Test ms", "Leaf write ms", "Leaf load ms"], changes)
    table("Executed / reused queries", ["Nodes", "Cold", "Warm", "Leaf", "Equivalent", "Test"],
          [[n, *(f"{a:,} / {b:,}" for a, b in values)] for n, values in counters.items()])


def evidence(groups):
    latency, work = [], []
    for (n, shape, jobs), runs in groups.items():
        require(n % 6 == 0 and n >= 12 and shape in ("pairs", "fanout"),
                "unexpected evidence fixture")
        units = n // 3
        affected = units if shape == "fanout" else 2
        expected = [(units, units), (0, 0), (affected, 1), (affected, 1), (1, 0)]
        for trial in runs:
            for row, (tests, proofs) in zip(trial, expected):
                require(row["functions"] == units and row["obligations"] == 2 * units,
                        "missing subjects or obligations")
                require(row["incremental"]["proofs_executed"] == proofs and
                        count(row, "test_executions") == tests, "wrong verification work")
        label = [units, shape, jobs]
        latency.append([*label, len(runs),
                        *(mid(runs, lambda t, i=i: t[i]["incremental"]["verify_ns"]) for i in range(5)),
                        mid(runs, lambda t: t[0]["disabled"]["verify_ns"]), *sizes(runs)])
        counts = [[(count(r, "query_executions"), count(r, "query_reused")) for r in t]
                  for t in runs]
        require(all(c == counts[0] for c in counts), "inconsistent query counts")
        work.append([*label, affected, *(f"{a:,} / {b:,}" for a, b in counts[0])])
    base = ["Functions", "Shape", "Jobs"]
    table("Verification with a test and contract per function", base +
          ["Runs", "Cold ms", "Warm ms", "Leaf ms", "Equivalent ms", "Test ms",
           "Disabled ms", "Store MiB", "Peak MiB"], latency)
    table("Affected tests and executed / reused queries", base +
          ["Leaf tests", "Cold", "Warm", "Leaf", "Equivalent", "Test"], work)


def structural(groups):
    rows = []
    for key, runs in groups.items():
        timings = [mid(runs, lambda t, field=field: t[0][field], 1e9)
                   for field in ("write_ns", "load_ns", "resolve_ns")]
        rows.append([*key, *timings, mid(runs, lambda t: t[0]["reverse_ns"]),
                     runs[0][0]["direct_dependents"], mid(runs, lambda t: t[2]["write_ns"], 1e9),
                     *sizes(runs)])
    table("Graph storage and resolution", ["Nodes", "Shape", "Jobs", "Write s", "Load s",
          "SCC s", "Reverse ms", "Edges", "Leaf write s", "Store MiB", "Peak MiB"], rows)


def authoring(rows):
    groups = defaultdict(list)
    for row in rows:
        groups[(row["nodes"], row["shape"])].append(row["timings_ns"])
    fields = ["open_search", "search", "repeat_query", "reverse", "impact", "mutation",
              "repeat_draft", "diff"]
    table("Authoring latency in milliseconds", ["Nodes", "Shape", "Runs", *fields],
          [[*key, len(records), *(mid(records, lambda r, f=f: r[f], digits=4) for f in fields)]
           for key, records in sorted(groups.items())])


def tokens(rows):
    require(all(r["tokens"]["encoding"] == "o200k_base" for r in rows), "unexpected encoding")
    groups = defaultdict(list)
    for row in rows:
        groups[(row.get("selected_tools", False), row["structured_only"])].append(row)
    require((False, False) in groups, "missing default mode")
    runs = sorted(row["run"] for row in groups[False, False])
    require(len(set(runs)) == len(runs), "repeated trial")
    summary = []
    for (selected, compact), group in sorted(groups.items()):
        require((selected, not compact) in groups and sorted(r["run"] for r in group) == runs,
                "expected paired runs")
        counts = {r.get("catalog_tools") for r in group}
        require(len(counts) == 1, "mixed tool counts")
        count = counts.pop()
        summary.append(["Selected" if selected else "Full", count or "unknown",
                        "Structured only" if compact else "Default", len(group),
                        *(median(r["tokens"][field] for r in group)
                          for field in ("requests", "responses"))])
    table("Demo F wire tokens", ["Catalog", "Tools", "Mode", "Runs", "Request tokens",
                                "Response tokens"], summary)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--scaling", action="store_true", help="show pipeline scaling ranges")
    mode.add_argument("--phases", action="store_true", help="show per-phase pipeline times in seconds")
    args = parser.parse_args()
    data = read(args.input)
    workload = data[0]["workload"]
    if workload != "pipeline" and (args.scaling or args.phases):
        parser.error("--scaling and --phases require pipeline measurements")
    if args.phases:
        phases(trials(data))
    elif workload == "pipeline":
        pipeline(trials(data), args.scaling)
    elif workload == "evidence":
        evidence(trials(data))
    elif workload == "graph":
        structural(trials(data))
    elif workload == "authoring":
        authoring(data)
    elif workload == "mcp":
        tokens(data)
    else:
        parser.error("unrecognized workload")
