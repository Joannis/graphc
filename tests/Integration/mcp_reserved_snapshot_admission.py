"""Check admission for small pinned reads when the ordered lane is at capacity."""

import argparse
import json
import os
from pathlib import Path
import select
import sys
from tempfile import TemporaryDirectory

from dispatch_probe import baseline

# The server's default queue ceiling. The probe leaves this limit in force.
QUEUE_CAPACITY = 256


def queue_refused(result):
    details = result.get("structuredContent", {})
    return (result["isError"] and details.get("error") == "rate_limit"
            and details.get("message") == "too many queued tool calls")


def observe(bin_dir, work, *, expect_reserved):
    database = work / "admission.sqlite"
    snapshot = baseline.seed(bin_dir / "graphc", database, json.loads(baseline.GATE_FIXTURE.read_text())["changes"])
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE, "timeout_ms": 15_000, "max_calls": 1,
            "command": [sys.executable, "-B", baseline.__file__, "--provider", str(work)],
        }},
    }))
    command = [bin_dir / "graph-mcp", "--db", database, "--structured-only", "--capabilities", grants]
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        node, = baseline.call(client, "search", kind="function", text="fahrenheit", match="name")["items"]
        node_id = node["id"]
        slow = client.request("tools/call", baseline.tool_params("execute", id=node_id, args=[42], live=True))
        try:
            if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("provider did not acknowledge the blocking live call")
            ordered = baseline.tool_params("query", id=node_id)
            pending = [client.request("tools/call", ordered) for _ in range(QUEUE_CAPACITY)]
            overflow = client.request("tools/call", ordered)
            excess = client.wait(overflow, timeout=5)
            assert queue_refused(excess), excess
            pinned = client.request("tools/call", baseline.tool_params("query", id=node_id, snapshot=snapshot))
            reply = client.wait(pinned, timeout=5)
            admitted = not queue_refused(reply)
            if admitted:
                assert baseline.value(reply)["id"] == node_id
            assert client.rpc("ping", {}) == {}, "protocol control must stay available at capacity"
        finally:
            os.write(release, b"G")

        assert baseline.value(client.wait(slow))["result"] == 68.0
        refused = sum(queue_refused(client.wait(identifier)) for identifier in pending) + 1
        assert admitted == expect_reserved, "pinned read admission differs from the expected queue policy"
        assert refused >= 1
        return {"ordered_submissions": QUEUE_CAPACITY + 1, "queue_refusals": refused,
                "pinned_read_admitted_while_gated": admitted, "control_available": True}


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--bin", type=Path, required=True)
    cli.add_argument("--expect", choices=["baseline", "reserved"], required=True)
    options = cli.parse_args()
    with TemporaryDirectory(prefix="graphc-mcp-admission-") as temp:
        print(json.dumps(observe(options.bin.resolve(), Path(temp), expect_reserved=options.expect == "reserved"),
                         sort_keys=True))


if __name__ == "__main__":
    main()
