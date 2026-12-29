#!/usr/bin/env python3
"""Measure equivalent typed reuse calls against a seeded local stdlib over MCP."""

import argparse
import base64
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
BASE64_BYTES = dict(BASE64, capability="encoding.base64_encode_bytes", output="bytes")
BASE64_BYTES_EXAMPLE = {"args": [{"hex": "fbff"}], "expected": {"hex": "2b2f383d"}}
MINIMUM = {"capability": "math.min", "params": ["i64", "i64"], "output": "i64"}
CASES = (
    ("base64", BASE64, {"args": [{"hex": "fbff"}], "expected": "+/8="}),
    ("base64_bytes", BASE64_BYTES, BASE64_BYTES_EXAMPLE),
    ("minimum", MINIMUM, {"args": [-8, 11], "expected": -8}),
)
SELECTION_REPLY = "selection/1"
TOOLS = "graph.workflow,stdlib.find,graph.execute,graph.begin,graph.create,graph.abort"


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


def revision_hex(reply, mode):
    revision = reply["revision"]
    if mode == "selection":
        assert len(revision) == 43, reply
        decoded = base64.b64decode(revision + "=", altchars=b"-_", validate=True)
        assert base64.urlsafe_b64encode(decoded).decode() == revision + "=", reply
        return decoded.hex()
    return revision


def consume_selection(client, snapshot, request, example, subject):
    draft = client.call("begin")
    assert draft["base"] == snapshot, draft
    try:
        params = request["params"] if "params" in request else [request["input"]]
        wrapper = client.call(
            "create", tx=draft["tx"], kind="function",
            payload={"interface": {"params": params, "result": request["output"]},
                     "effects": ["memory"] if request.get("effects") == "memory" else [],
                     "body": ["call", subject, *(["arg", i] for i in range(len(params)))]})
        observed = client.call("execute", tx=draft["tx"], id=wrapper["id"], args=example["args"])
        assert observed["result"] == example["expected"], observed
    finally:
        assert client.call("abort", tx=draft["tx"])["aborted"]


def wire_tokens(count, trace):
    return sum(count(line) for _, line in trace)


def measure(binary, database, snapshot, mode, samples, count, pin_lookup_wire):
    rows = []
    for sample in range(samples):
        with WireClient(binary, database, "--structured-only", "--no-mutation-testing",
                        "--tools", TOOLS, "-O2") as client:
            tools = client.rpc("tools/list", {})["tools"]
            schema = next(tool["inputSchema"] for tool in tools if tool["name"] == "graph.workflow")
            setup = list(client.trace)
            setup_wire = wire_tokens(count, setup)
            for name, request, example in CASES:
                if mode == "semantic":
                    effects = MEMORY if request.get("effects") == "memory" else []
                    selection_request = {"semantic": dict(request, effects=effects)}
                elif mode == "selection":
                    selection_request = dict(request, reply=SELECTION_REPLY)
                else:
                    selection_request = request
                args = dict(intent="discover", snapshot=snapshot, request=selection_request,
                            examples=[example])
                before = len(client.trace)
                start = time.perf_counter_ns()
                reply = client.call("workflow", **args)
                elapsed = time.perf_counter_ns() - start
                assert reply["status"] == "reused", reply
                call = client.trace[before:]
                assert len(call) == 2, call
                before = len(client.trace)
                consume_selection(client, snapshot, request, example, reply["id"])
                task_elapsed = time.perf_counter_ns() - start
                follow_up = client.trace[before:]
                selection_wire = wire_tokens(count, call)
                follow_up_wire = wire_tokens(count, follow_up)
                task_wire = selection_wire + follow_up_wire
                rows.append(dict(
                    sample=sample, capability=name, subject=reply["id"],
                    revision=revision_hex(reply, mode), evidence=reply["evidence"],
                    milliseconds=elapsed / 1e6, task_ms=task_elapsed / 1e6,
                    arguments=count(wire_json(args)),
                    workflow_schema=count(wire_json(schema)),
                    response=count(wire_json(reply)), retries=0,
                    request_wire=count(call[0][1]), response_wire=count(call[1][1]),
                    total_wire=selection_wire, follow_up_wire=follow_up_wire, task_wire=task_wire,
                    task_with_setup_wire=task_wire + setup_wire + pin_lookup_wire,
                    trace=call, follow_up_trace=follow_up,
                ))
            first = rows[-len(CASES)]
            first["setup_trace"] = setup
            first["setup_wire"] = setup_wire
            first["tools_list_wire_response"] = count(setup[-1][1])
            first["session_wire"] = wire_tokens(count, client.trace)
            first["session_with_pin_lookup_wire"] = first["session_wire"] + pin_lookup_wire
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True, help="directory with graph-mcp")
    parser.add_argument("--project", type=Path, required=True, help="already initialized project")
    parser.add_argument("--mode", choices=["semantic", "compact", "selection"], required=True)
    parser.add_argument("--samples", type=int, default=5)
    options = parser.parse_args()
    if options.samples < 1:
        parser.error("--samples must be positive")
    import tiktoken

    tokenizer = tiktoken.get_encoding("o200k_base")
    def count(message):
        return len(tokenizer.encode_ordinary(message))

    db = options.project / ".graphc" / "graph.sqlite"
    binary = options.bin.resolve() / "graph-mcp"
    with WireClient(binary, db, "--structured-only", "--tools", "graph.history") as client:
        snapshot = client.call("history")["head"]
        pin_trace = client.trace
    pin_lookup_wire = wire_tokens(count, pin_trace)
    rows = measure(binary, db, snapshot, options.mode, options.samples, count, pin_lookup_wire)

    def stats(values, key):
        data = [row[key] for row in values]
        return {"median": statistics.median(data), "min": min(data), "max": max(data)}

    summary = {}
    for case, _, _ in CASES:
        values = [row for row in rows if row["capability"] == case]
        summary[case] = {
            key: stats(values, key)
            for key in ("arguments", "workflow_schema", "response", "retries", "request_wire",
                        "response_wire", "total_wire", "milliseconds", "follow_up_wire",
                        "task_wire", "task_with_setup_wire", "task_ms")
        }
    setup = [row for row in rows if "setup_wire" in row]
    summary["session"] = {
        key: stats(setup, key)
        for key in ("setup_wire", "tools_list_wire_response", "session_wire",
                    "session_with_pin_lookup_wire")
    }
    print(json.dumps({"mode": options.mode, "tokenizer": tokenizer.name,
                      "tiktoken": tiktoken.__version__, "snapshot": snapshot,
                      "pin_lookup_wire": pin_lookup_wire, "pin_lookup_trace": pin_trace,
                      "summary": summary, "samples": rows}, indent=2))
