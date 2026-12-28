"""Observe an acknowledged synthetic worker across cancellation of its MCP request."""

import argparse
import json
import os
from pathlib import Path
import select
import sys
from tempfile import TemporaryDirectory

from mcp_queued_publication_cancel import baseline, cancel, named


def provider(work):
    request = json.load(sys.stdin)
    assert request == {"name": baseline.CAPABILITY, "args": [42]}, request
    (work / "external-receipt").write_text("effect completed before cancellation\n")
    (work / "provider-pid").write_text(str(os.getpid()))
    (work / "ready").write_bytes(b"R")
    with (work / "release").open("rb") as release:
        assert release.read(1) == b"G"
    print(json.dumps({"result": 20.0}))


def observe(bin_dir, work, expect_cancelled):
    db = work / "running.sqlite"
    initial = baseline.seed(bin_dir / "graphc", db, json.loads(baseline.GATE_FIXTURE.read_text())["changes"])
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE, "timeout_ms": 15_000, "max_calls": 1,
            "command": [sys.executable, "-B", str(Path(__file__).resolve()), "--provider", str(work)],
        }},
    }))
    command = [bin_dir / "graph-mcp", "--db", db, "--structured-only", "--capabilities", grants]
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        subject, = named(client, "fahrenheit")
        subject_id = subject["id"]
        held = client.request("tools/call", baseline.tool_params("execute", id=subject_id, args=[42], live=True))
        try:
            if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("provider did not acknowledge the running call")
            pid = int((work / "provider-pid").read_text())
            follow_up = client.request("tools/call", baseline.tool_params("query", id=subject_id))
            pid_fd = os.pidfd_open(pid)
            try:
                cancel(client, held)
                ended_before_release = bool(select.select([pid_fd], [], [], 2)[0])
                assert ended_before_release == expect_cancelled, "running provider cleanup differs from expectation"
                assert (work / "external-receipt").read_text() == "effect completed before cancellation\n"
                pinned = baseline.call(client, "query", id=subject_id, snapshot=initial)
                assert pinned["id"] == subject_id
                if expect_cancelled:
                    assert baseline.value(client.wait(follow_up, timeout=4))["id"] == subject_id
            finally:
                os.close(pid_fd)
        finally:
            os.write(release, b"G")

        if not expect_cancelled:
            assert baseline.value(client.wait(held))["result"] == 68.0
            assert baseline.value(client.wait(follow_up))["id"] == subject_id
        assert (work / "external-receipt").is_file()
    return {"provider_ended_before_release": ended_before_release, "completed_external_receipt_persisted": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--provider", type=Path)
    parser.add_argument("--bin", type=Path)
    parser.add_argument("--expect", choices=["baseline", "cancelled"])
    args = parser.parse_args()
    if args.provider:
        provider(args.provider)
        return
    if not args.bin or not args.expect or not hasattr(os, "pidfd_open"):
        parser.error("set --bin and --expect on a Linux host supporting pidfd_open")
    with TemporaryDirectory(prefix="graphc-mcp-running-cancel-") as directory:
        print(json.dumps(observe(args.bin.resolve(), Path(directory), args.expect == "cancelled"), sort_keys=True))


if __name__ == "__main__":
    main()
