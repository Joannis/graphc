import json
import subprocess
import sys
import tempfile
from pathlib import Path

cli, mcp, fixture = sys.argv[1:]
example = Path(fixture).read_text()
fn = json.loads(example)["changes"][0]["args"]["id"]
with tempfile.TemporaryDirectory() as tmp:
    db = Path(tmp) / "protocol.sqlite"
    def command(tool, *extra, payload="", status=0):
        response = subprocess.run([cli, tool, db, *extra], input=payload, text=True,
                                  capture_output=True, check=False, timeout=30)
        assert response.returncode == status, response
        return json.loads(response.stderr if status == 1 else response.stdout)

    ambiguous = ["--policy", "release", "--policy", "default"]
    assert command("apply", *ambiguous, payload=example, status=1)["error"] == "usage"
    server = subprocess.run([mcp, "--db", db, *ambiguous], input="", text=True,
                            capture_output=True, check=False, timeout=30)
    assert server.returncode == 1 and "only one policy" in server.stderr
    assert not db.exists()
    assert command("apply", "--jobs", "4", "--policy", "critical", payload=example)["ok"]
    assert command("demo", status=1)["error"] == "demo"
    assert command("verify", "--policy", "--branch", "main", "default", status=1)["error"] == "policy"
    assert command("build", "--jobs", "--snapshot", "2", "4", status=1)["error"] == "options"
    assert command("verify", "--jobs", "4")["stats"]["query_executions"] == 0
    assert command("verify", "--jobs", "0", status=1)["error"] == "options"
    assert command("verify", "--jobs", "17", status=1)["error"] == "options"
    assert command("call", "graph.compile", "--jobs", "2")["stats"]["compilation_executions"] == 0
    assert command("apply", payload=example, status=1)["error"] == "exists"
    def call(name, **args):
        return command("call", "graph." + name, payload=json.dumps(args))

    assert call("execute", id=fn, args=[0])["result"] == 1
    assert "arith.addi" in call("compile", id=fn, emit="mlir")["ir"]
    assert "add i64" in call("compile", id=fn, emit="llvm_ir")["ir"]
    assert call("dependents", id=fn)["total"] == 2
    assert call("history")["items"] == [2, 1]
    stale = json.dumps({"if_base": 1, "changes": []})
    assert command("apply", payload=stale, status=1)["error"] == "conflict"
    edits = {"changes": [{"op": "graph.mutate", "args": {"id": fn, "body": 9}}]}
    report = command("apply", payload=json.dumps(edits), status=2)
    assert not report["ok"] and "committed" not in report
    failure = next(row for row in report["results"] if row["kind"] == "test")
    assert failure["subject"] == fn and failure["status"] == "failed"
    details = failure["details"]
    assert (details["args"], details["expected"], details["actual"]) == ([41], 42, 9)
    assert call("execute", id=fn, args=[0])["result"] == 1
    assert command("call", "graph.search", payload='{"limit":1,"limit":2}', status=1)["error"] == "json"

    session = subprocess.run([cli, "session", db], text=True, capture_output=True, check=True,
                             input='bad\n{"op":"graph.history"}\n{"op":"graph.search","args":{"kind":"test"}}\n')
    error, history, tests = map(json.loads, session.stdout.splitlines())
    assert error["error"] == "json" and history["items"] == [2, 1] and tests["total"] == 1

    process = subprocess.Popen([mcp, db], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    def frame(line):
        process.stdin.write(line + "\n")
        process.stdin.flush()
        return json.loads(process.stdout.readline())

    def rpc(method, args=None, version="2026-07-28", caps=True):
        meta = {"io.modelcontextprotocol/protocolVersion": version}
        if caps:
            meta["io.modelcontextprotocol/clientCapabilities"] = {}
        return frame(json.dumps({"jsonrpc": "2.0", "id": "t", "method": method,
                                 "params": {"_meta": meta, **(args or {})}}))

    assert frame("{")["error"]["code"] == -32700
    assert frame("[" * 150)["error"]["code"] == -32700
    assert frame("x" * (1024*1024+1))["error"]["code"] == -32700
    assert frame("[]")["error"]["code"] == -32600
    assert rpc("server/discover", caps=False)["error"]["code"] == -32602
    assert rpc("server/discover", version="1900-01-01")["error"]["code"] == -32022
    discovery = rpc("server/discover")["result"]
    assert "2026-07-28" in discovery["supportedVersions"]
    assert discovery["resultType"] == "complete"
    # Codex checks both cache fields before it requests the tool catalog.
    assert discovery["cacheScope"] == "private" and discovery["ttlMs"] == 60000
    guidance = discovery["instructions"]
    assert "MCP tools over the graphc CLI" in guidance
    # Codex can use just the first 512 characters when choosing tools.
    for entry in ("graph.describe", "graph.search", "stdlib.find", "graph.app_obligations"):
        assert entry in guidance[:512]
    assert "select:mcp__graphc__graph_query" in guidance
    assert rpc("ping")["result"]["resultType"] == "complete"
    assert rpc("unknown")["error"]["code"] == -32601
    catalog = rpc("tools/list")["result"]
    assert catalog["cacheScope"] == "private" and catalog["ttlMs"] == 60000
    tools = catalog["tools"]
    # Only the two small discovery tools should load up front in Claude Code.
    # The method registry, descriptions and schemas must still match the CLI.
    expected = json.loads(subprocess.check_output([cli, "tools"]))["tools"]
    for tool in expected:
        if tool["name"] in ("graph.describe", "graph.search"):
            tool["_meta"] = {"anthropic/alwaysLoad": True}
    assert tools == expected
    assert all(t["inputSchema"]["additionalProperties"] is False for t in tools)
    describe = next(tool for tool in tools if tool["name"] == "graph.describe")
    advertised = describe["inputSchema"]["properties"]["topic"]["enum"]
    assert advertised and len(advertised) == len(set(advertised))
    bad_topic = "unknown-test-topic"
    unknown = command("call", "graph.describe", payload=json.dumps({"topic": bad_topic}), status=1)
    assert unknown["error"] == "topic"
    prefix = f"unknown graph.describe topic '{bad_topic}'; valid topics: "
    assert unknown["message"].startswith(prefix), unknown
    assert sorted(unknown["message"][len(prefix):].split(", ")) == sorted(advertised), unknown
    for topic in advertised:
        documented = rpc("tools/call", {"name": "graph.describe", "arguments": {"topic": topic}})["result"]
        assert not documented["isError"], (topic, documented)
    assert rpc("tools/call", {"name": "graph.inject"})["error"]["code"] == -32602
    bad = rpc("tools/call", {"name": "graph.begin", "arguments": {"allow_spec_changes": True}})
    assert bad["result"]["isError"]
    good = rpc("tools/call", {"name": "graph.execute", "arguments": {"id": fn, "args": [41]}})
    assert good["result"]["structuredContent"]["result"] == 42
    assert "cacheScope" not in good["result"] and "ttlMs" not in good["result"]
    process.stdin.close()
    assert process.wait(timeout=10) == 0

    # Compact delivery is opt-in. Historic clients without structured output
    # keep receiving their text block even when the server uses that option.
    process = subprocess.Popen([mcp, db, "--structured-only"], stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, text=True)
    query = {"name": "graph.search", "arguments": {"kind": "function"}}
    modern = rpc("tools/call", query)["result"]
    assert modern["content"] == [] and modern["structuredContent"]["total"] == 1
    hello = frame(json.dumps({"jsonrpc": "2.0", "id": 0, "method": "initialize",
                              "params": {"protocolVersion": "2024-11-05"}}))["result"]
    assert hello["instructions"] == guidance
    assert "cacheScope" not in hello and "ttlMs" not in hello
    assert frame(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}))["result"] == {"tools": tools}
    legacy = frame(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                               "params": query}))["result"]
    assert json.loads(legacy["content"][0]["text"]) == modern["structuredContent"]
    process.stdin.close()
    assert process.wait(timeout=10) == 0

    # Restrict both protocol generations to the launcher's exact selection.
    selected = ["graph.query", "graph.search", "graph.preview", "graph.mutate"]
    process = subprocess.Popen([mcp, "--db", db, "--tools", ",".join(selected), "--structured-only"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    selected_discovery = rpc("server/discover")["result"]
    assert selected_discovery["cacheScope"] == "private" and selected_discovery["ttlMs"] == 0
    restricted = selected_discovery["instructions"]
    assert "MCP tools over the graphc CLI" in restricted
    assert "graph.describe" not in restricted and "graph.begin" not in restricted
    assert "select:mcp__" not in restricted
    partial = rpc("tools/list")["result"]
    assert partial["cacheScope"] == "private" and partial["ttlMs"] == 0
    assert [t["name"] for t in partial["tools"]] == [t["name"] for t in tools if t["name"] in selected]
    for tool in partial["tools"]:
        if tool["name"] == "graph.preview":
            changes = tool["inputSchema"]["properties"]["changes"]
            assert changes["items"]["properties"]["op"]["enum"] == ["graph.mutate"]
        else:
            assert tool in tools
    assert rpc("tools/call", query)["result"]["structuredContent"] == modern["structuredContent"]
    for hidden in ["graph.begin", "graph.execute", "graph.commit"]:
        assert rpc("tools/call", {"name": hidden})["error"]["code"] == -32602
    hello = frame(json.dumps({"jsonrpc": "2.0", "id": 0, "method": "initialize",
                              "params": {"protocolVersion": "2025-11-25"}}))["result"]
    assert hello["instructions"] == restricted
    legacy = frame(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}))["result"]
    assert legacy == {"tools": partial["tools"]}
    hidden = frame(json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                               "params": {"name": "graph.execute", "arguments": {"id": fn, "args": [0]}}}))
    assert hidden["error"]["code"] == -32602
    process.stdin.close()
    assert process.wait(timeout=10) == 0
