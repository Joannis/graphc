#!/usr/bin/env python3
"""Measure equivalent typed reuse calls against a seeded local stdlib over MCP."""

import argparse
import json
import statistics
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client


MEMORY = ["memory.read", "memory.write", "heap.allocate"]
BASE64 = {
    "capability": "encoding.base64_encode", "input": {"view": "bytes"},
    "output": "string", "effects": "memory",
}
MINIMUM = {"capability": "math.min", "params": ["i64", "i64"], "output": "i64"}
CASES = (
    ("base64", BASE64, {"args": [{"hex": "fbff"}], "expected": "+/8="}),
    ("minimum", MINIMUM, {"args": [-8, 11], "expected": -8}),
)


def wire_json(message):
    return json.dumps(message, separators=(",", ":"))


class ReadTrace:
    def __init__(self, stdout, trace):
        self.stdout = stdout
        self.trace = trace

    def readline(self):
        line = self.stdout.readline()
        self.trace.append(["received", line])
        return line

    def close(self):
        self.stdout.close()


class WireClient(Client):
    def __init__(self, *args):
        self.trace = []
        super().__init__(*args)

    def initialize(self):
        self.process.stdout = ReadTrace(self.process.stdout, self.trace)
        super().initialize()

    def send(self, message):
        self.trace.append(["sent", wire_json(message) + "\n"])
        super().send(message)


def measure(binary, database, snapshot, mode, samples, count):
    rows = []
    for sample in range(samples):
        with WireClient(binary, database, "--structured-only", "--no-mutation-testing",
                        "--tools", "graph.workflow,stdlib.find,graph.execute", "-O2") as client:
            tools = client.rpc("tools/list", {})["tools"]
            schema = next(tool["inputSchema"] for tool in tools if tool["name"] == "graph.workflow")
            for name, request, example in CASES:
                if mode == "semantic":
                    request = {"semantic": dict(request, effects=MEMORY if request.get("effects")
                                                == "memory" else [])}
                args = dict(intent="discover", snapshot=snapshot, request=request, examples=[example])
                before = len(client.trace)
                start = time.perf_counter_ns()
                reply = client.call("workflow", **args)
                elapsed = time.perf_counter_ns() - start
                assert reply["status"] == "reused", reply
                call = client.trace[before:]
                assert len(call) == 2, call
                rows.append(dict(
                    sample=sample, capability=name, subject=reply["id"], revision=reply["revision"],
                    milliseconds=elapsed / 1e6, arguments=count(wire_json(args)),
                    workflow_schema=count(wire_json(schema)),
                    response=count(wire_json(reply)), retries=0,
                    request_wire=count(call[0][1]), response_wire=count(call[1][1]),
                    total_wire=sum(count(line) for _, line in call), trace=call,
                ))
            setup = client.trace[:-2 * len(CASES)]
            first = rows[-len(CASES)]
            first["setup_trace"] = setup
            first["setup_wire"] = sum(count(line) for _, line in setup)
            first["tools_list_wire_response"] = count(setup[-1][1])
            first["session_wire"] = sum(count(line) for _, line in client.trace)
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True, help="directory with graph-mcp")
    parser.add_argument("--project", type=Path, required=True, help="already initialized project")
    parser.add_argument("--mode", choices=["semantic", "compact"], required=True)
    parser.add_argument("--samples", type=int, default=5)
    options = parser.parse_args()
    if options.samples < 1:
        parser.error("--samples must be positive")
    import tiktoken

    tokenizer = tiktoken.get_encoding("o200k_base")
    db = options.project / ".graphc" / "graph.sqlite"
    binary = options.bin.resolve() / "graph-mcp"
    with Client(binary, db, "--structured-only") as client:
        snapshot = client.call("history")["head"]
    rows = measure(binary, db, snapshot, options.mode, options.samples,
                   lambda message: len(tokenizer.encode_ordinary(message)))
    def stats(values, key):
        data = [row[key] for row in values]
        return {"median": statistics.median(data), "min": min(data), "max": max(data)}

    summary = {}
    for case, _, _ in CASES:
        values = [row for row in rows if row["capability"] == case]
        summary[case] = {
            key: stats(values, key)
            for key in ("arguments", "workflow_schema", "response", "retries", "request_wire",
                        "response_wire", "total_wire", "milliseconds")
        }
    setup = [row for row in rows if "setup_wire" in row]
    summary["session"] = {
        key: stats(setup, key)
        for key in ("setup_wire", "tools_list_wire_response", "session_wire")
    }
    print(json.dumps({"mode": options.mode, "tokenizer": tokenizer.name,
                      "tiktoken": tiktoken.__version__, "snapshot": snapshot,
                      "summary": summary, "samples": rows}, indent=2))
