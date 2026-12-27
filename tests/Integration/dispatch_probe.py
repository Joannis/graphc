"""Check whether quick MCP replies arrive during a gated live call."""

import argparse
import json
import os
from pathlib import Path
import select
import shutil
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "benchmarks"))
import throughput as baseline


def probe(graphc, graph_mcp, work):
    database = work / "gate.sqlite"
    changes = json.loads(baseline.GATE_FIXTURE.read_text())["changes"]
    baseline.seed(graphc, database, changes)
    grants = work / "grants.json"
    grants.write_text(json.dumps({
        "format": "graphc.capabilities/1",
        "grants": {baseline.CAPABILITY: {
            "interface": baseline.INTERFACE,
            "timeout_ms": 15_000,
            "max_calls": 1,
            "command": [sys.executable, "-B", baseline.__file__, "--provider", str(work)],
        }},
    }))

    command = [graph_mcp, "--db", database, "--structured-only", "--capabilities", grants]
    with (baseline.pipe(work / "ready") as ready, baseline.pipe(work / "release") as release,
          baseline.PipelinedClient(command) as client):
        match, = baseline.call(client, "search", kind="function", text="fahrenheit")["items"]
        slow = client.request("tools/call", baseline.tool_params("execute", id=match["id"], args=[42], live=True))
        pending = {}
        early = {}
        try:
            if not select.select([ready], [], [], 5)[0] or os.read(ready, 1) != b"R":
                raise TimeoutError("provider did not acknowledge the live graph call")
            pending = {name: client.request(name, {}) for name in ("ping", "tools/list")}
            for name, request_id in pending.items():
                try:
                    early[name] = client.wait(request_id, timeout=1)
                except TimeoutError:
                    pass
        finally:
            os.write(release, b"G")

        assert baseline.value(client.wait(slow))["result"] == 68.0
        replies = dict(early)
        for name, request_id in pending.items():
            if name not in replies:
                replies[name] = client.wait(request_id)
        assert replies["ping"] == {}
        assert any(tool["name"] == "graph.query" for tool in replies["tools/list"]["tools"])
    return list(early)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, help="directory containing graphc and graph-mcp")
    parser.add_argument("--expect", choices=["serialized", "concurrent"], required=True)
    args = parser.parse_args()
    if args.bin:
        graphc, graph_mcp = (args.bin.resolve() / name for name in ("graphc", "graph-mcp"))
    else:
        graphc, graph_mcp = (shutil.which(name) for name in ("graphc", "graph-mcp"))
    if not graphc or not graph_mcp:
        parser.error("set --bin or add graphc and graph-mcp to PATH")

    with TemporaryDirectory(prefix="graphc-dispatch-probe-") as directory:
        early = probe(graphc, graph_mcp, Path(directory))
    expected = ["ping", "tools/list"] if args.expect == "concurrent" else []
    assert early == expected, f"{args.expect}: replies received before releasing the live call: {early}"
    print(f"MCP dispatch {args.expect}: replies received before releasing the live call: {early}")


if __name__ == "__main__":
    main()
