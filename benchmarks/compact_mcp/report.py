"""Summarize complete paired runs only, accounting for setup separately."""
import json
import statistics
import sys
from pathlib import Path

ARMS = ("mcp", "compact_mcp")
TASKS = ("edit", "reuse", "refactor")


def rows(path):
    records = [json.loads(line) for line in Path(path).read_text().splitlines()]
    index = {(r["project"], r["arm"]): r for r in records}
    if len(records) != len(index) or set(index) != {(t, a) for t in TASKS for a in ARMS}:
        raise ValueError(f"{path}: missing, extra or duplicate trial")
    return index


def report(results, tokens):
    for task in TASKS:
        judges = [results[task, arm]["judge"] for arm in ARMS]
        if judges[0] != judges[1]:
            raise ValueError(f"{task}: acceptance mismatch")
    for arm in ARMS:
        trials = [results[t, arm] for t in TASKS]
        counts = [tokens[t, arm] for t in TASKS]
        if any(t["agent_turns"] != c["turns"] for t, c in zip(trials, counts)):
            raise ValueError("turn mismatch")
        data = {k: sum(t[k] for t in trials) for k in
                ("accepted", "verification_failures", "round_trips", "request_bytes", "response_bytes")}
        data.update({k: sum(c[k] for c in counts) for k in
                     ("system", "user", "tool", "assistant", "stateless_prompt", "turns")})
        data["setup_bytes"] = sum(sum(t["setup_wire"][:2]) for t in trials)
        data["setup_trips"] = sum(t["setup_wire"][2] for t in trials)
        for key in ("agent", "total"):
            data[key + "_median_ms"] = round(statistics.median(t[key + "_ns"] for t in trials) / 1e6, 2)
        print(json.dumps(dict(arm=arm, **data)))


if __name__ == "__main__":
    report(rows(sys.argv[1]), rows(sys.argv[2]))
