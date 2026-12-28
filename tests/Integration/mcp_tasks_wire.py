"""Exercise the MCP 2026-07-28 Tasks wire contract against the stdio server."""

import argparse
import datetime
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from time import monotonic, sleep

from mcp_queued_publication_cancel import baseline, named
from mcp_request_deadline import acknowledged, prepare


EXTENSION = "io.modelcontextprotocol/tasks"
PROTOCOL = "2026-07-28"


def params(values=None, *, negotiated=True):
    capabilities = {"extensions": {EXTENSION: {}}} if negotiated else {}
    return {**(values or {}), "_meta": {"io.modelcontextprotocol/protocolVersion": PROTOCOL,
                                      "io.modelcontextprotocol/clientCapabilities": capabilities}}


def tool(client, operation, *, negotiated=True, **args):
    return client.rpc("tools/call", params(baseline.tool_params(operation, **args), negotiated=negotiated))


def request_error(client, method, expected, values=None, *, negotiated=True):
    try:
        client.rpc(method, params(values, negotiated=negotiated))
    except RuntimeError as err:
        assert f"'code': {expected}" in str(err), err
    else:
        raise AssertionError(f"Expected error {expected} for {method}")


def get(client, identifier):
    result = client.rpc("tasks/get", params({"taskId": identifier}))
    assert result["taskId"] == identifier and result["resultType"] == "complete", result
    return result


def terminal(client, identifier):
    expires = monotonic() + 10
    while monotonic() < expires:
        result = get(client, identifier)
        if result["status"] != "working":
            return result
        sleep(result["pollIntervalMs"] / 1000)
    raise TimeoutError("task did not settle")


def task_id(result):
    assert result["resultType"] == "task" and result["status"] == "working", result
    assert result["ttlMs"] is None and result["pollIntervalMs"] > 0
    for key in ("createdAt", "lastUpdatedAt"):
        assert datetime.datetime.fromisoformat(result[key].replace("Z", "+00:00")).tzinfo is not None
    assert not any(key in result for key in ("content", "result", "error")), result
    return result["taskId"]


def discovery_and_retention(bin_dir, root, supported):
    db = root / "retention.sqlite"
    command = [bin_dir / "graph-mcp", "--db", db, "--structured-only"]
    with baseline.PipelinedClient(command, timeout=15) as client:
        discover = client.rpc("server/discover", params())
        formats = discover["capabilities"].get("extensions", {})
        assert (EXTENSION in formats) == supported, discover
        synchronous = tool(client, "verify", negotiated=False)
        assert synchronous["resultType"] == "complete" and baseline.value(synchronous)["ok"]
        if not supported:
            unchanged = tool(client, "verify")
            assert unchanged["resultType"] == "complete" and baseline.value(unchanged)["ok"]
            request_error(client, "tasks/get", -32601, {"taskId": "not-present"})
            return {"advertised": False, "ordinary_result": "complete"}
        timed = params(baseline.tool_params("verify"))
        timed["_meta"]["graphc/timeoutMs"] = 60000
        ordinary = client.rpc("tools/call", timed)
        assert ordinary["resultType"] == "complete" and baseline.value(ordinary)["ok"]
        known = []
        for _ in range(24):
            identifier = task_id(tool(client, "verify"))
            known.append(identifier)
            completed = terminal(client, identifier)
            assert completed["status"] == "completed" and baseline.value(completed["result"])["ok"]
            assert completed["ttlMs"] >= 300_000
        assert len(set(known)) == 24
        overflow = tool(client, "verify")
        assert overflow["resultType"] == "complete" and baseline.value(overflow)["ok"]
        assert get(client, known[0])["status"] == "completed"
        request_error(client, "tasks/get", -32021, {"taskId": known[0]}, negotiated=False)
    with baseline.PipelinedClient(command) as restarted:
        request_error(restarted, "tasks/get", -32602, {"taskId": known[0]})
    return {"advertised": True, "retained_tasks": len(known), "ordinary_result_at_capacity": True,
            "old_connection_task_accessible": False}


def live_tasks(bin_dir, work):
    work.mkdir()
    snapshot, command = prepare(bin_dir, work)
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command, timeout=15) as client):
        subject, = named(client, "fahrenheit")
        execute = {"id": subject["id"], "args": [42], "live": True}
        number = client.request("tools/call", params(baseline.tool_params("execute", **execute)))
        active = task_id(client.wait(number))
        acknowledged(ready)
        try:
            assert get(client, active)["status"] == "working"
            client.notify("notifications/cancelled", {"requestId": number})
            assert client.rpc("ping", params()) == {"resultType": "complete"}
            assert get(client, active)["status"] == "working"
            assert client.rpc("tasks/update", params({"taskId": active, "inputResponses": {}})) == {
                "resultType": "complete"}
            queued = task_id(tool(client, "verify", snapshot=snapshot))
            assert client.rpc("tasks/cancel", params({"taskId": queued})) == {"resultType": "complete"}
            assert get(client, queued)["status"] == "cancelled"
            assert get(client, active)["status"] == "working"
        finally:
            os.write(release, b"G")
        result = terminal(client, active)
        assert result["status"] == "completed" and baseline.value(result["result"])["result"] == 68.0

        active = task_id(tool(client, "execute", **execute))
        acknowledged(ready)
        try:
            assert client.rpc("tasks/cancel", params({"taskId": active})) == {"resultType": "complete"}
            assert terminal(client, active)["status"] == "cancelled"
        finally:
            os.write(release, b"G")
        missing = task_id(tool(client, "execute", id="00000000-0000-4000-8000-000000000001", args=[]))
        completed = terminal(client, missing)
        assert completed["status"] == "completed" and completed["result"]["isError"], completed
        request_error(client, "tools/call", -32602, baseline.tool_params("unavailable"))
        for method in ("tasks/get", "tasks/cancel", "tasks/update"):
            request_error(client, method, -32602, {"taskId": "not-issued", "inputResponses": {}})
    return {"queued_cancelled": True, "running_cancelled": True, "legacy_notification_kept_task": True,
            "tool_error_completed": True, "unknown_tool_protocol_error": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--expect", choices=("baseline", "tasks"), required=True)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="graphc-mcp-tasks-wire-") as temp:
        work = Path(temp)
        bin_dir = args.bin.resolve()
        report = discovery_and_retention(bin_dir, work, args.expect == "tasks")
        if args.expect == "tasks":
            report.update(live_tasks(bin_dir, work / "provider"))
        print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
