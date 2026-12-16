#!/usr/bin/env python3
"""Extract and specify a helper on a new branch of the telemetry demo, using only MCP."""
import argparse
import json
from pathlib import Path
from agent import Client, contract, ARG, RESULT


def extract(server, database, branch):
    with Client(server, database, "--policy", "release", "-O2", "--jobs", "2",
                "--structured-only") as client:
        call = client.call
        head = call("branch", name=branch)
        tx = call("begin", branch=branch)["tx"]
        matches = call("search", kind="function", text="record_reading", tx=tx)
        assert matches["total"] == 1
        subject = matches["items"][0]["id"]
        sites = call("expressions", id=subject, operation="ge", tx=tx)
        assert sites["total"] == 1
        path = sites["items"][0]["path"]
        selected = call("expressions", tx=tx, id=subject, path=path, depth=0, verbose=True)
        assert selected["body"] == ["ge", ["arg", 1], ["arg", 2]]
        request = dict(tx=tx, id=subject, if_revision=sites["revision"],
                       path=path, name="is_alert")
        plan = call("extract", **request, preview=True)
        assert plan["arguments"] == [["arg", 1], ["arg", 2]]
        assert plan["interface"] == {"params": ["i64", "i64"], "result": "bool"}
        assert not plan["effects"] and not plan["contracts_to_review"]
        helper = plan["helper"]["id"]
        staged = call("extract", **request, helper_id=helper)
        assert staged["staged"] and staged["snapshot"] == plan["snapshot"]
        call("add_test", tx=tx, subject=helper, name="alerts_at_threshold",
             args=[-42, -42], expected=True)
        call("create", tx=tx, kind="contract", name="inclusive_threshold",
             payload=contract(helper, ["eq", RESULT, ["not", ["lt", ARG, ["arg", 1]]]]))
        verified = call("verify", tx=tx, verbose=True)
        assert verified["ok"]
        commit = call("commit", tx=tx)
        assert commit["stats"]["query_executions"] == 0
        stats = verified["stats"]
        return {"branch": branch, "base": head["commit"], "commit": commit["committed"],
                "caller": subject, "path": path, "helper": helper, "captures": plan["arguments"],
                "call_depth_bound": plan["depth_bound"], "verified": verified["obligations"],
                "compiled": stats["queries"]["compile"]["nodes"],
                "reproduced": stats["queries"]["reproduce"]["nodes"],
                "tests": stats["queries"]["run_test"]["nodes"],
                "contracts": stats["queries"]["verify_contract"]["nodes"],
                "commit_executions": commit["stats"]["query_executions"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--db", type=Path, required=True, help="telemetry demo database")
    parser.add_argument("--branch", default="alerts", help="new branch from main")
    args = parser.parse_args()
    if not args.db.is_file():
        parser.error("build a telemetry demo first with examples/telemetry.py")
    print(json.dumps(extract(args.bin / "graph-mcp", args.db, args.branch)))
