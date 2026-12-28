#!/usr/bin/env python3
"""Measure the existing Base64 filter under a pinned worker throughput budget."""

import argparse
import base64
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import Client
from base64_filter import MAIN, SOLVER, changes


def run(bin_dir, root, size, minimum):
    mcp = bin_dir / "graph-mcp"
    db = root / "base64.sqlite"
    policy = root / "throughput.json"
    flags = ("--structured-only", "--no-mutation-testing", "-O2", *SOLVER)
    source = ("graphc-bench!" * (size // 12 + 1))[:size]
    with Client(mcp, db, *flags, "--policy", "release") as client:
        tx = client.call("begin")["tx"]
        client.call("batch", tx=tx, changes=list(changes()))
        release = client.call("commit", tx=tx)
        assert release["ok"], release
        known = client.call("execute", id=MAIN, args=[], input="foobar")
        assert known["output"]["data"] == base64.b64encode(b"foobar").decode()
        selected = client.call("budget", id=MAIN, observe=False)
        budget = {"format": "graphc.engineering-budget/1", "id": MAIN,
                  "mode": "required", "allowed_effects": ["input", "output"],
                  "environment": selected["environment"],
                  "workload": {"rows": [[]], "input": source, "samples": 7},
                  "limits": {"throughput_bytes_per_s": minimum, "deterministic": True},
                  "tolerance_percent": 15}
    policy.write_text(json.dumps({"format": "graphc.policy/3", "require": [
        "integration_tests_passed", "reproducible_artifact"], "budgets": [budget]}))
    with Client(mcp, db, *flags, "--policy-file", policy) as client:
        reply = client.rpc("tools/call", {"name": "graph.verify", "arguments": {
            "verbose": True, "snapshot": release["committed"]}})
        report = reply["structuredContent"]
        return {"baseline_release": {"snapshot": release["snapshot"],
                                     "obligations": release["obligations"],
                                     "stats": release["stats"]},
                "policy": report["policy_digest"], "ok": report["ok"],
                "input_bytes": len(source.encode()), "budget": report["budgets"][0],
                "stats": report["stats"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--input-bytes", type=int, default=65_536)
    parser.add_argument("--minimum-throughput", type=int, default=1)
    args = parser.parse_args()
    if not 1 <= args.input_bytes <= 120_000 or args.minimum_throughput < 1:
        parser.error("expected 1..120000 input bytes and a positive throughput bound")
    with tempfile.TemporaryDirectory() as work:
        report = run(args.bin.resolve(), Path(work), args.input_bytes, args.minimum_throughput)
    print(json.dumps(report, indent=2, sort_keys=True))
    raise SystemExit(0 if report["ok"] else 1)


if __name__ == "__main__":
    main()
