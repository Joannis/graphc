#!/usr/bin/env python3
"""Exercise engineering budgets and the policy boundary over stdio MCP."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client

SUBJECT = "5fdc0b9a-2064-4192-a133-62d30eac916e"
CANDIDATE = "5fdc0b9a-2064-4192-a133-62d30eac916f"
SLOW = "5fdc0b9a-2064-4192-a133-62d30eac9170"


def crash_recovery(mcp, db, journal, flags, snapshot):
    with Client(mcp, db, *flags, "--experiments", journal) as supervisor:
        selected = supervisor.call("budget", id=SLOW, observe=False)["checks"][0]["rule"]
        start = supervisor.call("experiment", action="start", id=SLOW, snapshot=snapshot,
                                budget_id=selected, timeout_ms=1000)
        attempt = start["attempt"]
        second = supervisor.call("experiment", action="start", id=SLOW, snapshot=snapshot,
                                 budget_id=selected, timeout_ms=1100)["attempt"]
        child = Client(mcp, db, *flags, "--experiments", journal)
        try:
            child.send({"jsonrpc": "2.0", "id": 77, "method": "tools/call", "params": {
                "name": "graph.experiment", "arguments": {"action": "advance", "attempt": attempt}
            }})
            end = time.monotonic() + 5
            while time.monotonic() < end:
                current = supervisor.call("experiment", action="status", attempt=attempt)
                if current["status"] == "running":
                    break
                assert current["status"] == "pending", current
                time.sleep(0.025)
            else:
                raise AssertionError("experiment failed to start before crash fixture deadline")
            busy = supervisor.call("experiment", action="advance", attempt=second)
            assert busy["status"] == "pending" and busy["reason"] == "idle_budget_occupied", busy
        finally:
            child.process.kill()
            child.process.stdin.close()
            child.process.wait(timeout=10)
        assert supervisor.call("experiment", action="status", attempt=attempt)["status"] == "running"
        time.sleep(2.1)
        recovered = supervisor.call("experiment", action="advance", attempt=attempt)
        assert recovered["generation"] == 4 and recovered["status"] == "inconclusive", recovered
        assert not recovered["changes"], recovered
        assert supervisor.call("history")["head"] == snapshot


def run(mcp, work):
    db = work / "graph.sqlite"
    policy = work / "policy.json"
    journal = work / "experiments.sqlite"
    base_flags = ["--structured-only", "--no-mutation-testing"]
    with Client(mcp, db, *base_flags, "--allow-spec-changes") as client:
        tx = client.call("begin")["tx"]
        for key, body in [(SUBJECT, ["arg", 0]), (CANDIDATE, ["add", ["arg", 0], 1])]:
            client.call("create", tx=tx, id=key, kind="function", payload={
                "interface": {"params": ["i64"], "result": "i64"},
                "effects": [], "body": body,
            })
        client.call("add_test", tx=tx, subject=SUBJECT, args=[3], expected=3)
        bound = 500000
        arg = ["arg", 0]
        client.call("create", tx=tx, id=SLOW, kind="function", payload={
            "interface": {"params": ["i64"], "result": "i64"}, "effects": [],
            "body": ["assert", ["and", ["ge", arg, 0], ["le", arg, bound]],
                     ["fold", bound, arg, 0, ["add", ["local", 0], ["local", 1]]]],
        })
        client.call("add_test", tx=tx, subject=SLOW, args=[0], expected=0)
        committed = client.call("commit", tx=tx)
        assert committed["ok"], committed
        snapshot = committed["committed"]
        info = client.call("budget", id=SUBJECT)
        rule = {"format": "graphc.engineering-budget/1", "id": SUBJECT,
                "mode": "required", "allowed_effects": [],
                "environment": info["environment"],
                "workload": {"rows": [[4], [9]], "samples": 3},
                "limits": {"peak_arena_bytes": 0, "arena_allocations": 0,
                           "deterministic": True}}
        draft = client.call("begin")["tx"]
        interface = {"params": ["i64"], "result": "i64"}
        fs_net = client.call("create", tx=draft, kind="function", payload={
            "interface": interface, "effects": [],
            "capabilities": {"filesystem.read": interface, "network.connect": interface},
            "body": ["external", "network.connect", ["external", "filesystem.read", ["arg", 0]]],
        })["id"]
        effects = {"format": rule["format"], "id": fs_net, "mode": "required", "allowed_effects": []}
        forbidden = client.call("budget", id=fs_net, request=effects, tx=draft)
        checked = forbidden["checks"][0]
        assert checked["status"] == "failed", checked
        assert checked["metrics"]["effects"]["violations"] == [
            "external:filesystem.read", "external:network.connect"], checked
        assert forbidden["stats"]["jit_links"] == 0, forbidden
        assert client.call("abort", tx=draft)["aborted"]
        report = client.call("budget", id=SUBJECT, request=rule)["checks"][0]
        assert report["status"] == "passed", report
        assert report["metrics"]["deterministic"]["status"] == "passed", report
        assert not report["reusable"]
        stale = dict(rule, environment=dict(rule["environment"], processor="foreign"))
        assert client.call("budget", id=SUBJECT, request=stale)["checks"][0]["status"] == "stale"
        bad = dict(rule, limits={"latency_ns": 0}, tolerance_percent=25)
        assert client.call("budget", id=SUBJECT, request=bad)["checks"][0]["status"] == "failed"
    document = {"format": "graphc.policy/3", "require": [], "budgets": [rule]}
    policy.write_text(json.dumps(document))
    flags = [*base_flags, "--policy-file", policy]
    with Client(mcp, db, *flags) as client:
        assert client.call("verify")["ok"]
        assert client.call("budget", id=SUBJECT, observe=False)["checks"][0]["status"] == "pending"
        refused = client.call("experiment", action="start", error=True)
        assert refused["error"] == "experiment_disabled", refused
        release = client.call("release_plan", id=SUBJECT)
        assert client.call("release_plan", id=SUBJECT)["review"] == release["review"]
    with Client(mcp, db, *flags, "--experiments", journal) as client:
        budget = client.call("budget", id=SUBJECT)["checks"][0]["rule"]
        options = dict(id=SUBJECT, snapshot=snapshot, budget_id=budget,
                       candidate=CANDIDATE, timeout_ms=10000)
        start = client.call("experiment", action="start", **options)
        assert start["status"] == "pending"
        attempt = start["attempt"]
        assert client.call("experiment", action="start", **options)["reused"]
        assert client.call("experiment", action="pause", attempt=attempt)["status"] == "paused"
    with Client(mcp, db, *flags, "--experiments", journal) as client:
        assert client.call("experiment", action="status", attempt=attempt)["status"] == "paused"
        assert client.call("experiment", action="resume", attempt=attempt)["status"] == "pending"
        ready = threading.Barrier(2)

        def advance():
            with Client(mcp, db, *flags, "--experiments", journal) as peer:
                ready.wait(timeout=10)
                return peer.call("experiment", action="advance", attempt=attempt)

        with ThreadPoolExecutor(max_workers=2) as pool:
            first, second = pool.submit(advance), pool.submit(advance)
            replies = [first.result(timeout=30), second.result(timeout=30)]
        assert sum(not reply["reused"] for reply in replies) == 1, replies
        outcome = client.call("experiment", action="status", attempt=attempt)
        assert outcome["generation"] == 5, outcome
        assert outcome["status"] == "inconclusive", outcome
        assert not outcome["changes"], outcome
        assert outcome["evidence"]["reason"] == "candidate_excluded", outcome
        assert outcome["evidence"]["observations"][0]["excluded"][0]["verification"]["status"] == "disproven"
        assert client.call("experiment", action="advance", attempt=attempt)["reused"]
        options.pop("candidate")
        cancel = client.call("experiment", action="start", **options)["attempt"]
        assert client.call("experiment", action="cancel", attempt=cancel)["status"] == "cancelled"
        assert client.call("experiment", action="advance", attempt=cancel)["changes"] == []
        assert client.call("execute", id=SUBJECT, args=[12])["result"] == 12
    document["budgets"] = [dict(rule, limits={"throughput_bytes_per_s": 1})]
    policy.write_text(json.dumps(document))
    with Client(mcp, db, *flags) as client:
        verify = client.call("verify", verbose=True, error=True)
        assert not verify["ok"], verify
        assert verify["budgets"][0]["status"] == "unknown", verify
        assert client.call("release_plan", id=SUBJECT, error=True)["error"] == "release_policy"
        tx = client.call("begin")["tx"]
        failed = client.call("commit", tx=tx, error=True)
        assert not failed["ok"], failed
        assert client.call("abort", tx=tx)["aborted"]
    document["budgets"] = [dict(rule, id=SLOW, mode="advisory", workload={
        "rows": [[500000]], "samples": 2})]
    policy.write_text(json.dumps(document))
    crash_recovery(mcp, db, journal, flags, snapshot)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    opts = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(opts.bin.resolve() / "graph-mcp", Path(work))


if __name__ == "__main__":
    main()
