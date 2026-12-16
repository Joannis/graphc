"""Use the server's own schema and examples to create an executable graph."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, mcp, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client

schema = json.loads(subprocess.check_output([cli, "tools", "graph.describe"]))
with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "empty.sqlite"
    with Client(mcp, db, "--policy", "critical", "--structured-only") as client:
        tools = client.rpc("tools/list", {})["tools"]
        assert schema in tools
        call = client.call
        topics = call("describe")["topics"]
        assert topics == schema["inputSchema"]["properties"]["topic"]["enum"]
        spec = {topic: call("describe", topic=topic) for topic in topics}
        assert spec["policy"]["publication"] == "critical"
        assert spec["policy"]["access"] == "implementation"
        assert call("describe", topic="private_key", error=True)["error"] == "topic"
        assert call("search")["total"] == 0
        changes = spec["example"]["changes"]
        payloads = {edit["args"]["kind"]: edit["args"]["payload"] for edit in changes}
        assert payloads["function"] == spec["function"]["payload"]
        assert payloads["contract"] == spec["contract"]["payload"]
        assert payloads["proof"] == spec["contract"]["proof_payload"]
        assert payloads["test"] == spec["test"]["unit"]
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=changes)
        for suite in ("property", "fuzz"):
            call("add_test", tx=tx, **spec["test"][suite])
        report = call("commit", tx=tx)
        assert report["ok"] and report["stats"]["test_cases"] == 129
        unit = spec["test"]["unit"]
        executed = call("execute", id=unit["subject"], args=unit["args"])
        assert executed["result"] == unit["expected"] == 42
        assert executed["stats"]["compilation_executions"] == 0
        assert call("verify")["stats"]["query_executions"] == 0
