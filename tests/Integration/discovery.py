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
        assert {**schema, "_meta": {"anthropic/alwaysLoad": True}} in tools
        call = client.call
        topics = call("describe")["topics"]
        assert topics == schema["inputSchema"]["properties"]["topic"]["enum"]
        spec = {topic: call("describe", topic=topic) for topic in topics}
        info = json.loads(subprocess.check_output([cli, "version"]))
        assert spec["policy"]["worker_isolation"] == info["worker_isolation"]
        assert spec["policy"]["publication"] == "critical"
        assert spec["policy"]["access"] == "implementation"
        err = call("describe", topic="private_key", error=True)
        assert err["error"] == "topic"
        assert "overview" in err["message"]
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

        # A reviewed commit also pins metadata, even if the semantic digest
        # stays constant as another editor advances the source branch.
        original = call("branch", name="drafts/rename")
        page = call("branches", limit=1)
        assert page["total"] == 2 and page["items"] == [original]
        assert call("branches", offset=page["next"])["items"][0]["branch"] == "main"
        target = call("begin")["tx"]
        source = call("begin", branch=original["branch"])["tx"]
        call("mutate", tx=source, id=unit["subject"], name="renamed")
        updated = call("commit", tx=source)
        assert updated["snapshot"] == original["snapshot"] and updated["committed"] != original["commit"]
        args = {"source": original["branch"], "tx": target}
        assert call("merge", **args, if_source=0, error=True)["error"] == "range"
        stale = call("merge", **args, if_source=original["commit"], error=True)
        assert stale["error"] == "conflict" and call("diff", tx=target)["total"] == 0
        head = call("branches")["items"][0]
        merged = call("merge", **args, if_source=head["commit"])
        assert merged["source_commit"] == updated["committed"] and merged["staged"] == 1
        assert call("commit", tx=target)["stats"]["query_executions"] == 0
        assert call("query", id=unit["subject"], fields=["metadata"])["name"] == "renamed"
