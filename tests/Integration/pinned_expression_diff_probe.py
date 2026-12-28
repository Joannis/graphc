"""Compare committed expression diffs with stateful and unpublished views."""

import argparse
import json
import os
from pathlib import Path
import select
import sys
from tempfile import TemporaryDirectory
from uuid import NAMESPACE_URL, uuid5

from dispatch_probe import baseline


def probe(binary_dir, work):
    database = work / "gate.sqlite"
    changes = json.loads(baseline.GATE_FIXTURE.read_text())["changes"]
    subject = str(uuid5(NAMESPACE_URL, "graphc.tests/pinned-dispatch-subject"))
    changes.append({"op": "graph.create", "args": {
        "id": subject, "kind": "function", "name": "pinned_subject",
        "payload": {"interface": {"params": ["i64"], "result": "i64"},
                    "effects": [], "body": ["arg", 0]},
    }})
    changes.append({"op": "graph.add_test", "args": {"subject": subject, "args": [17], "expected": 17}})
    pinned = baseline.seed(binary_dir / "graphc", database, changes)
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE, "timeout_ms": 15_000, "max_calls": 1,
            "command": [sys.executable, "-B", baseline.__file__, "--provider", str(work)],
        }},
    }))
    command = [binary_dir / "graph-mcp", "--db", database, "--structured-only",
               "--timeout-ms", "20000", "--capabilities", grants]
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        live, = baseline.call(client, "search", kind="function", text="fahrenheit")["items"]
        tx = baseline.call(client, "begin")["tx"]
        head_body = ["add", ["arg", 0], 0]
        baseline.call(client, "mutate", tx=tx, id=subject, name="current_subject", body=head_body)
        changed = baseline.call(client, "commit", tx=tx)
        assert changed["committed"] > pinned
        assert baseline.call(client, "query", id=subject, fields=["payload"])["payload"]["body"] == head_body
        assert not baseline.call(client, "search", kind="function", match="name", text="pinned_subject")["items"]

        head = changed["committed"]
        expected = baseline.call(client, "diff", snapshot=head, **{"from": pinned}, id=subject)
        assert expected["base"] == pinned and expected["commit"] == head and expected["items"]

        tx = baseline.call(client, "begin")["tx"]
        draft_body = ["sub", ["arg", 0], 0]
        baseline.call(client, "mutate", tx=tx, id=subject, body=draft_body)
        slow = client.request("tools/call", baseline.tool_params("execute", id=live["id"], args=[42], live=True))
        pending = {}
        early = {}
        try:
            if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("provider did not acknowledge the live graph call")
            pending["pinned search"] = client.request("tools/call", baseline.tool_params(
                "search", snapshot=pinned, kind="function", match="name", text="pinned_subject"))
            pending["pinned query"] = client.request("tools/call", baseline.tool_params(
                "query", snapshot=pinned, id=subject, fields=["payload"]))
            pending["pinned expression diff"] = client.request("tools/call", baseline.tool_params(
                "diff", snapshot=head, **{"from": pinned}, id=subject))
            pending["draft expression diff"] = client.request("tools/call", baseline.tool_params(
                "diff", tx=tx, id=subject))
            pending["branch expression diff"] = client.request("tools/call", baseline.tool_params(
                "diff", branch="main", **{"from": pinned}, id=subject))
            pending["summary diff"] = client.request("tools/call", baseline.tool_params(
                "diff", snapshot=head, **{"from": pinned}))
            pending["commit"] = client.request("tools/call", baseline.tool_params("commit", tx=tx))
            pending["future from"] = client.request("tools/call", baseline.tool_params(
                "diff", snapshot=head, **{"from": head + 1}, id=subject))
            pending["future target"] = client.request("tools/call", baseline.tool_params(
                "diff", snapshot=head + 1, **{"from": head}, id=subject))
            for name, request_id in pending.items():
                try:
                    early[name] = client.wait(request_id, timeout=1)
                except TimeoutError:
                    pass
        finally:
            os.write(release, b"G")

        assert baseline.value(client.wait(slow))["result"] == 68.0
        replies = {name: baseline.value(early[name] if name in early else client.wait(request_id))
                   for name, request_id in pending.items()}
        assert [node["id"] for node in replies["pinned search"]["items"]] == [subject]
        assert replies["pinned query"]["payload"]["body"] == ["arg", 0]
        assert replies["pinned expression diff"] == expected
        assert replies["branch expression diff"] == expected
        assert replies["draft expression diff"]["base"] == head and replies["draft expression diff"]["items"]
        assert replies["commit"]["committed"] == head + 1
        assert (replies["future from"]["base"], replies["future from"]["commit"]) == (head + 1, head)
        assert (replies["future target"]["base"], replies["future target"]["commit"]) == (head, head + 1)
    return list(early)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--expect", choices=["ordered-diff", "pinned-diff"], required=True)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="graphc-pinned-dispatch-") as directory:
        early = probe(args.bin.resolve(), Path(directory))
    expected = ["pinned search", "pinned query"]
    if args.expect == "pinned-diff":
        expected.append("pinned expression diff")
    assert early == expected, f"{args.expect}: replies before releasing the live call: {early}"
    print(f"MCP {args.expect}: early replies {early}, historical and draft values verified")


if __name__ == "__main__":
    main()
