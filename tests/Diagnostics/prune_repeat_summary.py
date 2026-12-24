#!/usr/bin/env python3
"""DO NOT MERGE. Only aggregate bounded numeric records from synthetic fixtures."""
from collections import Counter
from pathlib import Path
import re
import sys

KEYS = {"checks", "observed", "duplicate", "antecedent_sat", "antecedent_unsat",
        "unknown", "timeout", "timeout_after_sat", "timeout_after_unsat", "conflict",
        "skipped", "limited", "observer_ns", "solver_ns"}


def main(path):
    if not path.exists():
        print("repeat_profile missing")
        return 2
    if path.stat().st_size > 512 * 1024:
        print("repeat_profile exceeds bound")
        return 2
    data = path.read_text()
    if not data.endswith("\n"):
        print("repeat_profile incomplete final row")
        return 2
    totals = {stage:Counter() for stage in ("llvm_ir", "object")}
    for line in data.splitlines():
        stage, *rest = line.split()
        if stage not in totals or len(rest) != len(KEYS): raise ValueError("bad row")
        values = {}
        for item in rest:
            k, sep, v = item.partition("=")
            if k not in KEYS or k in values or sep != "=" or not re.fullmatch(r"[0-9]{1,18}", v):
                raise ValueError("bad counter")
            values[k] = int(v)
        if values["checks"] != values["observed"] + values["skipped"]:
            raise ValueError("inconsistent observation coverage")
        if not (values["duplicate"] <= values["observed"] <= values["checks"] <= 256 and
                values["timeout_after_sat"] + values["timeout_after_unsat"] <= values["timeout"] <= values["unknown"] <= values["checks"]):
            raise ValueError("inconsistent outcomes")
        totals[stage].update(values)
        totals[stage]["stage_runs"] += 1
        totals[stage]["stage_with_repeat_timeout"] += bool(values["timeout_after_sat"] or values["timeout_after_unsat"])
        # A sticky non-reusable flag remains if *any* genuine UNKNOWN in this
        # stage lacks an earlier conclusive result. Count fully covered stages,
        # not merely individual repeat timeouts that could save solver work.
        fully_observed = not values["skipped"] and not values["conflict"]
        totals[stage]["stage_all_unknown_repeat_timeout"] += bool(fully_observed and values["unknown"] and
            values["unknown"] == values["timeout_after_sat"] + values["timeout_after_unsat"])
        totals[stage]["stage_all_unknown_repeat_unsat"] += bool(fully_observed and values["unknown"] and
            values["unknown"] == values["timeout_after_unsat"])
        totals[stage]["stage_with_unknown"] += bool(values["unknown"])
        # Per-stage and aggregate measurement overhead; no proof data printed.
        if values["solver_ns"] and values["observer_ns"] * 100 > values["solver_ns"]:
            totals[stage]["observer_over_one_percent"] += 1
    for stage,total in totals.items():
        print(f"repeat_profile stage={stage} " + " ".join(f"{k}={v}" for k,v in sorted(total.items())))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(Path(sys.argv[1])))
    except (OSError, ValueError, KeyError, IndexError):
        print("repeat_profile malformed or unavailable")
        raise SystemExit(2)
