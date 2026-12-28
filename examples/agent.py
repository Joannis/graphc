#!/usr/bin/env python3
"""Demo F. All graph discovery, changes, verification and execution go over MCP."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path


class Client:
    def __init__(self, binary, database, *options, tokenizer=None):
        source = [] if database is None else ["--db", database]
        self.process = subprocess.Popen(
            [binary, *source, *options], text=True,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.sequence = 0
        self.structured_only = "--structured-only" in options
        self.request_bytes = self.response_bytes = 0
        self.tokenizer = tokenizer
        self.request_tokens = self.response_tokens = 0
        self.initialize()

    def initialize(self):
        reply = self.rpc("initialize", {
            "protocolVersion": "2025-11-25", "capabilities": {},
            "clientInfo": {"name": "graphc-example", "version": "1"}})
        assert reply["protocolVersion"] == "2025-11-25"
        self.send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def send(self, message):
        line = json.dumps(message, separators=(",", ":")) + "\n"
        self.request_bytes += len(line.encode())
        if self.tokenizer:
            self.request_tokens += len(self.tokenizer.encode_ordinary(line))
        self.process.stdin.write(line)
        self.process.stdin.flush()

    def rpc(self, method, params):
        self.sequence += 1
        self.send({"jsonrpc": "2.0", "id": self.sequence, "method": method, "params": params})
        response = self.process.stdout.readline()
        self.response_bytes += len(response.encode())
        if self.tokenizer:
            self.response_tokens += len(self.tokenizer.encode_ordinary(response))
        reply = json.loads(response)
        assert reply["jsonrpc"] == "2.0" and reply["id"] == self.sequence, reply
        assert "error" not in reply, reply
        return reply["result"]

    def call(self, operation, /, *, error=False, **arguments):
        name = operation if operation.startswith("stdlib.") else "graph." + operation
        reply = self.rpc("tools/call", {"name": name, "arguments": arguments})
        data = reply["structuredContent"]
        if self.structured_only:
            assert reply["content"] == []
        else:
            assert json.loads(reply["content"][0]["text"]) == data
        assert reply["isError"] == error, (operation, data)
        return data

    def upload(self, data, *, expect_digest=None):
        """Upload in bounded frames for graph.execute or graph.fixture."""
        limits = self.call("describe", topic="input")
        if len(data) > limits["max_bytes"]:
            raise ValueError("input exceeds the server limit")
        step = limits["max_chunk_bytes"]
        first = {"bytes": len(data), "data": {"hex": data[:step].hex()}}
        if expect_digest is not None:
            first["expect_digest"] = expect_digest
        reply = self.call("input", **first)
        while not reply["complete"]:
            offset = reply["next"]
            reply = self.call("input", upload=reply["upload"], offset=offset,
                              data={"hex": data[offset:offset+step].hex()})
        assert reply["bytes"] == len(data)
        return reply["digest"]

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.process.stdin.close()
        try:
            if self.process.wait(timeout=10) != 0:
                raise RuntimeError("graph-mcp terminated unsuccessfully")
        finally:
            self.process.stdout.close()


ARG = ["arg", 0]
RESULT = ["result"]


def function(body):
    return {"interface": {"params": ["i64"], "result": "i64"}, "effects": [], "body": body}


def contract(subject, post, assumptions=(), pre=True):
    return {"subject": subject, "contract": {
        "requires": pre, "ensures": post, "assumptions": list(assumptions)}}


# The measured editing session needs these operations. The initial authoring
# and independent restart checks use separate clients and are excluded.
EDIT_TOOLS = (
    "graph.query,graph.search,graph.impact,graph.begin,graph.batch,graph.preview,"
    "graph.stage_review,graph.mutate,graph.add_test,graph.remove,graph.commit,"
    "graph.verify,graph.counterexamples,graph.compile,graph.execute,graph.diff"
)


def demo(binary, database, tokenizer=None, structured_only=False, selected_tools=False):
    with Client(binary, database, "--policy", "critical") as client:
        call = client.call
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, kind="function", name="increment",
                  payload=function(["add", ARG, 1]))
        call("create", tx=tx, kind="contract", name="successor",
             payload=contract(fn["id"], ["eq", RESULT, ["add", ARG, 1]]))
        initial = call("commit", tx=tx)

    extra = ["--structured-only"] if structured_only else []
    if selected_tools:
        extra.extend(["--tools", EDIT_TOOLS])
    with Client(binary, database, "--policy", "critical", *extra, tokenizer=tokenizer) as client:
        call = client.call
        tools = client.rpc("tools/list", {})["tools"]
        assert any(t["name"] == "graph.mutate" for t in tools)
        if selected_tools:
            assert {t["name"] for t in tools} == set(EDIT_TOOLS.split(","))
        found = call("search", kind="function", text="increment")["items"][0]
        subject = found["id"]
        info = call("query", id=subject, fields=["interface", "obligations"])
        spec_id = info["obligations"][0]["id"]
        spec = call("query", id=spec_id, fields=["contract"])["contract"]
        assert spec["ensures"] == ["eq", RESULT, ["add", ARG, 1]]
        impact = call("impact", id=subject)
        assert [row["id"] for row in impact["items"]] == [spec_id]
        edits = [
            {"op": "graph.mutate", "args": {"id": subject, "if_revision": found["revision"],
                                            "body": ["add", ARG, 2]}},
            {"op": "graph.add_test", "args": {"subject": subject, "args": [41], "expected": 42}},
        ]
        preview = call("preview", changes=edits)
        assert not preview["staged"] and preview["impact"]["compile_candidates"] == 1
        assert preview["impact"]["evidence_invalidated"]["contract"] == 1
        test = preview["generated"][0]
        tx = call("begin")["tx"]
        staged = call("stage_review", tx=tx, review=preview["review"])
        assert staged["staged"] and staged["change_count"] == len(edits)
        assert staged["snapshot"] == preview["snapshot"]
        failed = call("verify", tx=tx, error=True)
        assert {e["status"] for e in failed["results"]} == {"failed", "disproven"}
        cases = call("counterexamples", tx=tx, id=subject)
        assert cases["total"] == 2
        rejected = call("commit", tx=tx, error=True)
        assert not rejected["ok"] and "committed" not in rejected
        assert call("remove", tx=tx, id=test["id"], error=True)["error"] == "protected"
        assert call("query", id=subject)["revision"] == found["revision"]
        call("mutate", tx=tx, id=subject, body=["sub", ARG, -1])
        fixed = call("verify", tx=tx, verbose=True)
        assert fixed["ok"] and fixed["obligations"] == 2
        compiled = call("compile", tx=tx, id=subject)
        assert compiled["stats"]["compilation_executions"] == 0
        executed = call("execute", tx=tx, id=subject, args=[41])
        assert executed["result"] == 42
        changes = call("diff", tx=tx)
        assert any("obligation_added" in change["changes"] for change in changes["items"])
        assert any("evidence_invalidated" in change["changes"] for change in changes["items"])
        published = call("commit", tx=tx)
        assert published["ok"] and published["committed"] > initial["committed"]
        assert published["stats"]["query_executions"] == 0
        assert call("query", tx=tx, id=subject, error=True)["error"] == "transaction"
        wire = {"requests": client.request_bytes, "responses": client.response_bytes}
        tokens = {}
        if tokenizer:
            tokens["mcp_wire_tokens"] = {"encoding": tokenizer.name,
                                         "requests": client.request_tokens,
                                         "responses": client.response_tokens}

    with Client(binary, database) as client:
        actual = client.call("execute", id=subject, args=[41])
        assert actual["result"] == 42 and actual["stats"]["compilation_executions"] == 0
        assert client.call("verify")["stats"]["query_executions"] == 0
    return {"demo": "F", "subject": subject, "counterexamples": cases["total"],
            "structured_only": structured_only, "reviewed_changes": len(edits),
            "catalog_tools": len(tools), "selected_tools": selected_tools,
            "result": actual["result"], "committed": published["committed"],
            "commit_stats": published["stats"], "mcp_wire_bytes": wire, **tokens}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--tokens", action="store_true", help="measure wire tokens using tiktoken")
    parser.add_argument("--structured-only", action="store_true", help="omit the duplicate text result")
    parser.add_argument("--selected-tools", action="store_true", help="select the tools used for editing")
    options = parser.parse_args()
    encoding = None
    if options.tokens:
        import tiktoken
        encoding = tiktoken.get_encoding("o200k_base")
    with tempfile.TemporaryDirectory() as tmp:
        print(json.dumps(demo(options.bin / "graph-mcp", Path(tmp) / "agent.sqlite",
                              encoding, options.structured_only, options.selected_tools),
                         indent=2))
