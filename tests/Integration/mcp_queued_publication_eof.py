"""Observe whether closing a local MCP session starts a queued synthetic commit."""

import argparse
import json
import os
from pathlib import Path
import select
import sys
from tempfile import TemporaryDirectory
import time

from mcp_queued_publication_cancel import baseline, named


def linux_threads(process):
    return set(Path(f"/proc/{process.pid}/task").iterdir())


def wait_for_idle_lanes_to_stop(process, before):
    # The two idle dispatch lanes exit only after processing EOF. The ordered
    # lane remains in the acknowledged provider until the probe releases it.
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        assert process.poll() is None, "server exited before releasing the held call"
        if len(before - linux_threads(process)) >= 2:
            return
        time.sleep(0.01)
    raise TimeoutError("idle dispatch lanes did not stop after EOF")


def observe(bin_dir, work, expect_discarded):
    db = work / "eof.sqlite"
    initial = baseline.seed(bin_dir / "graphc", db, json.loads(baseline.GATE_FIXTURE.read_text())["changes"])
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE, "timeout_ms": 15_000, "max_calls": 1,
            "command": [sys.executable, "-B", baseline.__file__, "--provider", str(work)],
        }},
    }))
    command = [bin_dir / "graph-mcp", "--db", db, "--structured-only"]
    eof_options = ["--discard-on-eof"] if expect_discarded else []
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient([*command, *eof_options, "--capabilities", grants]) as client):
        subject, = named(client, "fahrenheit")
        subject_id = subject["id"]
        tx = baseline.call(client, "begin")["tx"]
        baseline.call(client, "mutate", tx=tx, id=subject_id, name="before_eof")
        assert baseline.call(client, "commit", tx=tx)["committed"] > initial
        tx = baseline.call(client, "begin")["tx"]
        baseline.call(client, "mutate", tx=tx, id=subject_id, name="queued_at_eof")
        held = client.request("tools/call", baseline.tool_params("execute", id=subject_id, args=[42], live=True))
        try:
            if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("provider did not acknowledge the held call")
            client.request("tools/call", baseline.tool_params("commit", tx=tx))
            assert client.rpc("ping", {}) == {}, "queued frame must be consumed before EOF"
            before = linux_threads(client.process)
            client.process.stdin.close()
            wait_for_idle_lanes_to_stop(client.process, before)
        finally:
            os.write(release, b"G")
        assert baseline.value(client.wait(held))["result"] == 68.0

    with baseline.PipelinedClient(command) as observer:
        visible = [node["id"] for node in named(observer, "queued_at_eof")]
        if expect_discarded:
            assert not visible, "the queued commit became visible after EOF"
            assert [node["id"] for node in named(observer, "before_eof")] == [subject_id]
        else:
            assert visible == [subject_id], "baseline did not execute the queued commit after EOF"
    return {"idle_lanes_stopped_before_provider_release": True, "queued_commit_became_visible": bool(visible)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--expect", choices=["baseline", "discarded"], required=True)
    args = parser.parse_args()
    if not sys.platform.startswith("linux") or not Path("/proc/self/task").is_dir():
        parser.error("the controlled EOF ordering check requires Linux /proc task observation")
    with TemporaryDirectory(prefix="graphc-mcp-eof-reference-") as directory:
        print(json.dumps(observe(args.bin.resolve(), Path(directory), args.expect == "discarded"), sort_keys=True))


if __name__ == "__main__":
    main()
