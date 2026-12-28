"""Probe queued and running MCP deadlines using a held synthetic provider."""

import argparse
import json
import os
from pathlib import Path
import select
import sys
from tempfile import TemporaryDirectory

from mcp_queued_publication_cancel import baseline, named
from mcp_running_cancellation import provider


def params(operation, timeout, **args):
    tool = baseline.tool_params(operation, **args)
    tool.setdefault("_meta", {})["graphc/timeoutMs"] = timeout
    return tool


def expect_timeout(result, stage):
    assert result["isError"], result
    error = result["structuredContent"]
    assert error["error"] == "timeout" and stage in error["message"], error


def optional_reply(client, request, seconds):
    try:
        return client.wait(request, timeout=seconds)
    except TimeoutError:
        return None


def prepare(bin_dir, work):
    database = work / "deadline.sqlite"
    changes = json.loads(baseline.GATE_FIXTURE.read_text())["changes"]
    initial = baseline.seed(bin_dir / "graphc", database, changes)
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE, "timeout_ms": 15_000, "max_calls": 1,
            "command": [sys.executable, "-B", str(Path(__file__).resolve()), "--provider", str(work)],
        }},
    }))
    command = [bin_dir / "graph-mcp", "--db", database, "--structured-only",
               "--capabilities", grants, "--timeout-ms", "10000"]
    return initial, command


def acknowledged(ready):
    if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
        raise TimeoutError("provider did not acknowledge the running request")


def queued(bin_dir, work, supported):
    initial, command = prepare(bin_dir, work)
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        subject, = named(client, "fahrenheit")
        subject_id = subject["id"]
        if supported:
            invalid = client.request("tools/call", params("query", 0, id=subject_id))
            try:
                client.wait(invalid)
            except RuntimeError as error:
                assert "-32602" in str(error) and "graphc/timeoutMs" in str(error), error
            else:
                raise AssertionError("invalid request timeout was accepted")
        tx = baseline.call(client, "begin")["tx"]
        baseline.call(client, "mutate", tx=tx, id=subject_id, name="deadline_publication")
        slow = client.request("tools/call", baseline.tool_params("execute", id=subject_id, args=[42], live=True))
        try:
            acknowledged(ready)
            request = client.request("tools/call", params("commit", 250, tx=tx))
            assert client.rpc("ping", {}) == {}, "protocol control must bypass blocked work"
            reply = optional_reply(client, request, 2)
            if supported:
                assert reply is not None, "no queued timeout while provider was held"
                expect_timeout(reply, "before dispatch")
                assert baseline.call(client, "query", snapshot=initial, id=subject_id)["id"] == subject_id
            else:
                assert reply is None, "baseline unexpectedly expired the queued request"
        finally:
            os.write(release, b"G")
        assert baseline.value(client.wait(slow))["result"] == 68.0
        before_retry = named(client, "deadline_publication")
        if supported:
            assert not before_retry, "an expired publication became visible"
            assert baseline.call(client, "commit", tx=tx)["committed"] > initial
        else:
            assert [node["id"] for node in before_retry] == [subject_id]
            assert baseline.value(client.wait(request))["committed"] > initial
        assert [node["id"] for node in named(client, "deadline_publication")] == [subject_id]
    return {"expired_while_held": reply is not None, "published_before_retry": bool(before_retry)}


def running(bin_dir, work, supported):
    initial, command = prepare(bin_dir, work)
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        subject, = named(client, "fahrenheit")
        subject_id = subject["id"]
        request = client.request("tools/call", params("execute", 2300, id=subject_id, args=[42], live=True))
        try:
            acknowledged(ready)
            pid = int((work / "provider-pid").read_text())
            pid_fd = os.pidfd_open(pid)
            try:
                reply = optional_reply(client, request, 4)
                ended = bool(select.select([pid_fd], [], [], 0)[0])
                assert ended == supported
                if supported:
                    assert reply is not None, "no timeout while provider was held"
                    expect_timeout(reply, "during execution")
                else:
                    assert reply is None, "baseline unexpectedly expired a running request"
            finally:
                os.close(pid_fd)
            assert (work / "external-receipt").is_file()
            assert baseline.call(client, "query", snapshot=initial, id=subject_id)["id"] == subject_id
        finally:
            os.write(release, b"G")
        if not supported:
            assert baseline.value(client.wait(request))["result"] == 68.0
    return {"provider_ended_before_release": ended, "completed_external_receipt_persisted": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--provider", type=Path)
    parser.add_argument("--bin", type=Path)
    parser.add_argument("--expect", choices=("baseline", "deadline"))
    args = parser.parse_args()
    if args.provider:
        provider(args.provider)
        return
    if not args.bin or not args.expect or not hasattr(os, "pidfd_open"):
        parser.error("set --bin and --expect on a Linux host supporting pidfd_open")
    with TemporaryDirectory(prefix="graphc-mcp-deadline-") as temp:
        root = Path(temp)
        stages = {}
        for observe in (queued, running):
            work = root / observe.__name__
            work.mkdir()
            stages[observe.__name__] = observe(args.bin.resolve(), work, args.expect == "deadline")
        print(json.dumps(stages, sort_keys=True))


if __name__ == "__main__":
    main()
