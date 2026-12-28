"""Observe MCP cancellation on either side of synthetic graph publication."""

import argparse
import json
import os
from pathlib import Path
import select
import sys
from tempfile import TemporaryDirectory

from dispatch_probe import baseline


def named(client, text):
    return baseline.call(client, "search", kind="function", match="name", text=text)["items"]


def cancel(client, request):
    client.notify("notifications/cancelled", {"requestId": request, "reason": "offline ordering check"})
    assert client.rpc("ping", {}) == {}, "protocol loop must still answer while work is gated"


def observe(bin_dir, work, expect_cancelled):
    db = work / "cancel.sqlite"
    initial = baseline.seed(bin_dir / "graphc", db, json.loads(baseline.GATE_FIXTURE.read_text())["changes"])
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE, "timeout_ms": 15_000, "max_calls": 1,
            "command": [sys.executable, "-B", baseline.__file__, "--provider", str(work)],
        }},
    }))
    command = [bin_dir / "graph-mcp", "--db", db, "--structured-only", "--capabilities", grants]
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        subject, = named(client, "fahrenheit")
        subject_id = subject["id"]
        tx = baseline.call(client, "begin")["tx"]
        baseline.call(client, "mutate", tx=tx, id=subject_id, name="queued_publication")
        slow = client.request("tools/call", baseline.tool_params("execute", id=subject_id, args=[42], live=True))
        try:
            if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("provider did not acknowledge the blocking live call")
            queued = client.request("tools/call", baseline.tool_params("commit", tx=tx))
            cancel(client, queued)
        finally:
            os.write(release, b"G")

        assert baseline.value(client.wait(slow))["result"] == 68.0
        visible = [node["id"] for node in named(client, "queued_publication")]
        if expect_cancelled:
            assert not visible, "the withdrawn queued commit became visible"
        else:
            assert visible == [subject_id], "baseline did not execute the withdrawn queued commit"
            assert baseline.value(client.wait(queued))["committed"] > initial

        tx = baseline.call(client, "begin")["tx"]
        baseline.call(client, "mutate", tx=tx, id=subject_id, name="completed_publication")
        completed = client.request("tools/call", baseline.tool_params("commit", tx=tx))
        assert baseline.value(client.wait(completed))["committed"] > initial
        cancel(client, completed)
        assert [node["id"] for node in named(client, "completed_publication")] == [subject_id]
        return {
            "withdrawn_commit_became_visible": bool(visible),
            "completed_commit_survived_late_cancellation": True,
            "protocol_ping_finished_while_live_call_was_gated": True,
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--expect", choices=["baseline", "cancelled"], required=True)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="graphc-mcp-cancel-reference-") as directory:
        print(json.dumps(observe(args.bin.resolve(), Path(directory), args.expect == "cancelled"), sort_keys=True))


if __name__ == "__main__":
    main()
