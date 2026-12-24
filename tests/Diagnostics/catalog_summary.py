#!/usr/bin/env python3
"""DO NOT MERGE. Aggregate bounded numeric metrics; no graph data or paths."""
import collections
from pathlib import Path
import re
import sys

MODES = {"cached", "uncached"}
PHASES = {"build", "release", "dependencies", "verification", "pack"}
RESOURCE = {"wall_us", "self_user_us", "self_sys_us", "children_user_us", "children_sys_us",
            "self_hwm_kib", "children_hwm_kib"}
COUNTS = {"solver_checks", "compilation_executions", "test_executions", "test_cases",
          "verification_executions", "query_executions", "query_reused", "cache_validations",
          "memory_hits", "jit_links"}
PROCESS = {"wall_us", "end_wall_us", "user_us", "sys_us", "children_hwm_kib"}


def values(fields, allowed):
    out = {}
    for token in fields:
        k, sep, v = token.partition("=")
        if not sep or k not in allowed or k in out or not re.fullmatch(r"[0-9]{1,18}", v):
            raise ValueError("bad numeric metric")
        out[k] = int(v)
    return out


def main(path):
    if not path.exists():
        print("catalog_profile missing")
        return 2
    if path.stat().st_size > 512 * 1024:
        raise ValueError("profile exceeds bound")
    labels, events, processes = {}, {}, {}
    text = path.read_text()
    if not text.endswith("\n"):
        text = text.rpartition("\n")[0]
    for line in text.splitlines()[:800]:
        fields = line.split()
        if not fields:
            continue
        if fields[0] == "label":
            if len(fields) != 3 or not re.fullmatch(r"std\.[a-z]+@[0-9]+\.[0-9]+\.[0-9]+", fields[2]):
                raise ValueError("invalid public label")
            i = int(fields[1])
            if not 1 <= i <= 44: raise ValueError("invalid release ordinal")
            labels[i] = fields[2]
        elif fields[0] == "phase":
            _, mode, index, phase, event, *rest = fields
            i = int(index)
            if not 0 <= i <= 44 or mode not in MODES or phase not in PHASES or event not in {"begin", "end", "failed"}:
                raise ValueError("bad phase metric")
            events[mode, i, phase, event] = values(rest, RESOURCE | COUNTS)
        elif fields[0] == "process":
            _, mode, status, *rest = fields
            if mode not in MODES or status not in {"completed", "failed", "timeout", "interrupted"}:
                raise ValueError("bad process metric")
            processes[mode] = (status, values(rest, PROCESS))
        else:
            raise ValueError("bad metric type")
    for mode in ("cached", "uncached"):
        proc = processes.get(mode)
        if proc:
            status, data = proc
            print(f"catalog_process mode={mode} status={status} " + " ".join(f"{k}={v}" for k,v in data.items() if k != "end_wall_us"))
        totals = collections.Counter()
        counts = collections.defaultdict(collections.Counter)
        completed = 0
        for i in range(1, 45):
            label = labels.get(i, f"release_{i}")
            for phase in ("release", "dependencies", "verification", "pack"):
                start = events.get((mode, i, phase, "begin"))
                end = events.get((mode, i, phase, "end")) or events.get((mode, i, phase, "failed"))
                if not start:
                    continue
                if not end:
                    # CLOCK_MONOTONIC is shared by Linux steady_clock and Python.
                    elapsed = proc[1]["end_wall_us"] - start["wall_us"] if proc else None
                    print(f"catalog_phase mode={mode} release={label} phase={phase} status=partial wall_us_to_process_exit={elapsed}")
                    continue
                elapsed = end["wall_us"] - start["wall_us"]
                cpu = sum(end[k] - start[k] for k in ("self_user_us", "self_sys_us", "children_user_us", "children_sys_us"))
                totals[phase] += elapsed
                completed += phase == "release" and (mode, i, phase, "end") in events
                details = {k:end[k] for k in COUNTS if k in end}
                counts[phase].update(details)
                print(f"catalog_phase mode={mode} release={label} phase={phase} status={'done' if (mode,i,phase,'end') in events else 'failed'} wall_us={elapsed} cpu_us={cpu} self_hwm_kib={end['self_hwm_kib']} children_hwm_kib={end['children_hwm_kib']} " + " ".join(f"{k}={v}" for k,v in sorted(details.items())))
        print(f"catalog_completed mode={mode} releases={completed} of=44")
        for phase in sorted(PHASES - {"build"}):
            print(f"catalog_total mode={mode} phase={phase} wall_us={totals[phase]} " + " ".join(f"{k}={v}" for k,v in sorted(counts[phase].items())))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(Path(sys.argv[1])))
    except (OSError, ValueError, KeyError, IndexError):
        print("catalog_profile malformed or unavailable")
        raise SystemExit(2)
