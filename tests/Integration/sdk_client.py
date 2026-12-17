"""Optional interoperability test using the official MCP Python SDK 1.x or 2.x."""

import asyncio
import json
import sys
import tempfile
from contextlib import asynccontextmanager
from importlib.metadata import version
from pathlib import Path

import mcp
from jsonschema import Draft202012Validator
from mcp.client.stdio import stdio_client


@asynccontextmanager
async def connect(binary, database, compact, specification=False, selected=None):
    params = mcp.StdioServerParameters(
        command=str(binary),
        args=["--db", str(database), "--policy", "critical"]
        + (["--structured-only"] if compact else [])
        + (["--allow-spec-changes"] if specification else [])
        + (["--tools", ",".join(selected)] if selected is not None else []),
    )
    if hasattr(mcp, "Client"):
        async with mcp.Client(params) as client:
            assert client.protocol_version == "2026-07-28"
            yield client, client.protocol_version
    else:
        async with (
            stdio_client(params) as (reader, writer),
            mcp.ClientSession(reader, writer) as client,
        ):
            hello = await client.initialize()
            assert hello.protocolVersion == "2025-11-25"
            yield client, hello.protocolVersion


async def tools(client, compact):
    catalog = (await client.list_tools()).model_dump(by_alias=True)["tools"]
    schemas = {}
    for tool in catalog:
        schema = tool["inputSchema"]
        Draft202012Validator.check_schema(schema)
        schemas[tool["name"]] = Draft202012Validator(schema)
    assert len(schemas) == len(catalog)

    async def call(method, *, error=False, **args):
        name = "graph." + method
        schemas[name].validate(args)
        result = (await client.call_tool(name, args)).model_dump(by_alias=True)
        assert result["isError"] == error, result
        data = result["structuredContent"]
        if compact:
            assert not result["content"]
        else:
            assert json.loads(result["content"][0]["text"]) == data
        return data

    return call, len(schemas)


async def exercise(binary, database):
    async with connect(binary, database, False) as (client, protocol):
        call, count = await tools(client, False)
        assert (await call("search"))["total"] == 0
        rules = await call("requirements", limit=1)
        assert rules["policy"] == "critical" and rules["total"] == 0
        assert "contracts_verified" in rules["require"]
        named = (await call("describe", topic="batch"))["changes"]
        proposed = await call("preview", changes=named)
        assert set(proposed["refs"]) == {"inc", "sample"}
        tx = (await call("begin"))["tx"]
        staged = await call("batch", tx=tx, changes=named, refs=proposed["refs"],
                            if_review=proposed["review"])
        assert staged["refs"] == proposed["refs"]
        execution = await call("execute", tx=tx, id=staged["refs"]["inc"], args=[41])
        assert execution["result"] == 42
        memory = await call("describe", topic="memory")
        make_buffer = await call("create", tx=tx, kind="function", payload={
            "interface": {"params": [], "result": "bytes"},
            "effects": ["memory"], "body": memory["example"]})
        allocated = await call("execute", tx=tx, id=make_buffer["id"], args=[], memory_bytes=64)
        assert allocated["result"] == {"hex": "41"}
        assert allocated["memory"] == {"budget_bytes": 64, "peak_bytes": 64, "allocations": 1}
        failed = await call("execute", tx=tx, id=make_buffer["id"], args=[], memory_bytes=63,
                            error=True)
        assert failed["error"] == "allocation" and failed["location"]["operation"] == "alloc"

        external = await call("describe", topic="capabilities")
        sensor = await call("create", tx=tx, kind="function", payload={
            "interface": {"params": [], "result": "f64"}, "effects": [],
            "capabilities": external["capabilities"], "body": external["expression"]})
        denied = await call("execute", tx=tx, id=sensor["id"], args=[], live=True, error=True)
        assert denied["error"] == "capability_denied"
        reading = await call("execute", tx=tx, id=sensor["id"], args=[], replay=external["replay"])
        assert reading["result"] == 18.5 and reading["external"]["mode"] == "replay"
        sample = await call("add_test", tx=tx, subject=sensor["id"], args=[],
                            expected=18.5, replay=external["replay"])
        assert (await call("verify", tx=tx, id=sample["id"]))["ok"]
        data = {"record": {"label": {"string": 4}, "samples": {"vector": "f32", "capacity": 3},
                           "count": "u64"}}
        fn = await call("create", tx=tx, kind="function", payload={
            "interface": {"params": [data], "result": data},
            "effects": [], "body": ["arg", 0]})
        value = {"label": "Δ\0\U0010ffff", "samples": [-0.125, 1.0], "count": 2**64 - 1}
        assert (await call("execute", tx=tx, id=fn["id"], args=[value]))["result"] == value
        scale = await call("create", tx=tx, kind="function", payload={
            "interface": {"params": ["f64"], "result": "f64"},
            "effects": [], "body": ["mul", ["arg", 0], 2.0]})
        await call("add_test", tx=tx, subject=scale["id"], args=[1.25], expected=2.5)
        await call("abort", tx=tx)
        changes = (await call("describe", topic="example"))["changes"]
        review = await call("preview", changes=changes)
        assert not review["staged"] and review["impact"]["compile_candidates"] == 1
        assert (await call("search"))["total"] == 0
        tx = (await call("begin"))["tx"]
        staged = await call("stage_review", tx=tx, review=review["review"])
        assert staged["staged"] and staged["change_count"] == len(changes)
        assert "changes" not in staged
        await call("stage_review", tx=tx, review=review["review"], error=True)
        assert staged["snapshot"] == review["snapshot"]
        subject = (await call("search", kind="function", tx=tx))["items"][0]["id"]
        assert (await call("search", tx=tx, text="increment", match="name"))["total"] == 1
        assert (await call("search", tx=tx, text=subject[:19], match="id"))["items"][0]["id"] == subject
        selected = await call("expressions", tx=tx, id=subject, operation="integer")
        root = await call("expressions", tx=tx, id=subject, path="", depth=0)
        root_id = root["items"][0]["expression_id"]
        plan = await call("extract", tx=tx, id=subject, expression_id=root_id,
                          if_revision=selected["revision"], name="helper", preview=True)
        assert not plan["staged"] and plan["contracts_to_review"] == 1
        literal = selected["items"][0]
        assert literal["path"] == "/2" and literal["value"] == 1
        await call("mutate", tx=tx, id=subject, if_revision=selected["revision"],
                   edits=[{"expression_id": literal["expression_id"], "body": 0}])
        delta = await call("diff", tx=tx, id=subject)
        assert root_id in {row["expression_id"] for row in delta["items"]}
        rejected = await call("commit", tx=tx, error=True)
        assert not rejected["ok"] and "committed" not in rejected
        assert (await call("search"))["total"] == 0
        await call("mutate", tx=tx, id=subject, body=["sub", ["arg", 0], -1])
        assert (await call("verify", tx=tx))["ok"]
        claim = (await call("search", kind="contract", tx=tx))["items"][0]["id"]
        exported = await call("smt", tx=tx, id=claim, part="violation")
        assert exported["violation"]["required"] == "unsat" and "(check-sat)" in exported["text"]
        assert exported["stats"]["solver_checks"] == 0
        committed = await call("commit", tx=tx)
        assert committed["stats"]["query_executions"] == 0
        assert (await call("search"))["total"] == len(changes)

    async with connect(binary, database, True) as (client, restarted):
        assert restarted == protocol
        call, after = await tools(client, True)
        assert after == count
        warm = await call("verify")
        assert warm["ok"] and warm["snapshot"] == committed["snapshot"]
        assert warm["stats"]["query_executions"] == 0
        executed = await call("execute", id=subject, inputs=[[41], [2**63 - 1], [-(2**63)]])
        assert executed["results"] == [42, -(2**63), 1 - 2**63]
        assert executed["stats"]["compilation_executions"] == 0
        site = await call("expressions", id=subject, expression_id=root_id, depth=0)
        assert site["items"][0]["operation"] == "sub" and site["items"][0]["path"] == ""
        assert (await call("commit", tx=tx, error=True))["error"] == "transaction"
        draft = (await call("begin"))["tx"]
        writer = await call("create", tx=draft, kind="function", payload={
            "interface": {"params": [], "result": "i64"}, "effects": ["output"],
            "body": ["fold", 16777216, 18, 0, ["emit", 65]]})
        assert {"invariant", "proof_index"} <= set(await call("describe", topic="contract"))
        rule = {"subject": writer["id"], "contract": {
            "requires": True, "ensures": ["eq", ["output_length"], 18], "assumptions": []}}
        invalid = await call("create", tx=draft, kind="contract", error=True,
                             payload={**rule, "invariant": ["result"]})
        assert invalid["error"] == "type" and invalid["location"]["field"] == "invariant"
        invariant = ["eq", ["output_length"], ["local", 1]]
        proof = await call("create", tx=draft, kind="contract",
                           payload={**rule, "invariant": invariant})
        value = await call("query", tx=draft, id=proof["id"], fields=["invariant"])
        assert value["invariant"] == invariant
        denied = await call("mutate", tx=draft, id=proof["id"], error=True,
                            payload={**rule, "invariant": True})
        assert denied["error"] == "protected"
        await call("add_test", tx=draft, subject=writer["id"], args=[], expected=65,
                   expected_output="A" * 18)
        assert (await call("verify", tx=draft))["ok"]
        buffer = (await call("execute", tx=draft, id=writer["id"], inputs=[[]] * 256))["outputs"][0]
        assert buffer["next"] == 16 and buffer["data"] == "A" * 16
        rest = await call("output", digest=buffer["digest"], offset=buffer["next"])
        assert rest["data"] == "AA" and "next" not in rest
        copied = await call("input", output_digest=buffer["digest"])
        part = await call("input", bytes=18, data={"hex": "41"}, expect_digest=copied["digest"])
        delivered = await call("input", upload=part["upload"], offset=1, data="A" * 17)
        assert delivered == copied
        reader = await call("create", tx=draft, kind="function", payload={
            "interface": {"params": [], "result": "i64"}, "effects": ["input"],
            "body": ["byte", 17]})
        read = await call("execute", tx=draft, id=reader["id"], args=[], input_digest=copied["digest"])
        assert read["result"] == 65 and read["input"]["bytes"] == 18
        fixture = await call("fixture", tx=draft, input_digest=copied["digest"], name="letters")
        repeated = await call("execute", tx=draft, id=reader["id"], args=[], input=fixture["reference"])
        assert repeated["input"] == read["input"] and repeated["result"] == 65
        case = await call("add_test", tx=draft, subject=reader["id"], args=[],
                          input=fixture["reference"], expected=65)
        assert (await call("verify", tx=draft, id=case["id"]))["ok"]
        layout = await call("describe", topic="layout")
        await call("batch", tx=draft, changes=[layout["change"]], summary_only=True)
        layout_id = layout["reference"]["ref"]
        trace = await call("explain", tx=draft, id=layout_id, query="type_layout")
        assert trace["cache_status"] == "current"
        ident = await call("create", tx=draft, kind="function", payload={
            "interface": layout["interface"], "effects": [], "body": ["arg", 0]})
        typed = await call("query", tx=draft, id=ident["id"], fields=["resolved_interface"])
        assert typed["resolved_interface"]["result"] == layout["change"]["args"]["payload"]["layout"]
        assert (await call("execute", tx=draft, id=ident["id"], args=[{"x": -1, "y": 2}]))["result"] == {"x": -1, "y": 2}
        constant = await call("describe", topic="constant")
        await call("batch", tx=draft, changes=[constant["change"]])
        primes = await call("create", tx=draft, kind="function", payload={
            "interface": {"params": ["i64"], "result": "i64"}, "effects": [],
            "body": constant["lookup"]})
        lookup = await call("execute", tx=draft, id=primes["id"], args=[2])
        assert lookup["result"] == 5
        sites = await call("expressions", tx=draft, id=primes["id"], operation="const",
                           target=constant["change"]["args"]["id"])
        assert sites["total"] == 1 and sites["items"][0]["path"] == "/1"
        await call("abort", tx=draft)
    selected = ["graph.query", "graph.search", "graph.preview", "graph.mutate"]
    async with connect(binary, database, True, selected=selected) as (client, _):
        call, subset = await tools(client, True)
        assert subset == len(selected)
        assert (await call("query", id=subject))["id"] == subject
        plan = await call("preview", changes=[
            {"op": "graph.mutate", "args": {"id": subject, "body": ["add", ["arg", 0], 1]}}
        ])
        assert not plan["staged"] and plan["review"]
    selected = ["graph.find", "graph.refactor", "graph.mutate", "graph.begin", "graph.stage_review",
                "graph.equivalence"]
    async with connect(binary, database, True, selected=selected) as (client, _):
        call, subset = await tools(client, True)
        assert subset == len(selected)
        pattern = ["sub", {"bind": "x", "type": "i64"}, -1]
        match = await call("find", pattern=pattern)
        assert match["total"] == 1 and match["items"][0]["expression_id"] == root_id
        plan = await call("refactor", equivalence={"roots": [subject]}, steps=[{
            "action": "replace", "pattern": pattern, "expect": 1,
            "replacement": ["add", {"use": "x"}, 1]}])
        assert plan["verified"] and not plan["staged"]
        assert plan["equivalence"]["status"] == "proven"
        draft = (await call("begin"))["tx"]
        staged = await call("stage_review", tx=draft, review=plan["review"])
        assert staged["staged"] and staged["snapshot"] == plan["snapshot"]
        check = await call("equivalence", tx=draft, id=subject, requires=["ge", ["arg", 0], 0])
        assert check["status"] == "proven" and check["snapshot"] == plan["snapshot"]
        assert (await call("find", tx=draft, pattern=pattern))["total"] == 0
        assert (await call("find", pattern=pattern))["total"] == 1
    async with connect(binary, database, True, specification=True) as (client, _):
        call, _ = await tools(client, True)
        draft = (await call("begin"))["tx"]
        change = (await call("describe", topic="module"))["change"]
        await call("batch", tx=draft, changes=[change])
        component = await call("component", tx=draft, module=change["args"]["id"])
        assert component["total"] == 5
        scoped = await call("verify", tx=draft, module=change["args"]["id"])
        assert scoped["snapshot"] == component["component"] and scoped["ok"]
        listing = await call("exports", tx=draft, name="increment", verbose=True)
        assert listing["items"][0]["id"] == subject
        checked = await call("execute", tx=draft, entry="increment", args=[41],
                             expect_interface=listing["public_interface"])
        assert checked["result"] == 42
        assert (await call("commit", tx=draft))["stats"]["query_executions"] == 0
        print(json.dumps({"sdk": version("mcp"), "protocol": protocol, "tools": count,
                          "results": executed["results"], "warm": warm["stats"]}))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        asyncio.run(exercise(Path(sys.argv[1]).resolve(), Path(work) / "sdk.sqlite"))
