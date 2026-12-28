"""Exercise a typed, offline reuse and review workflow over MCP stdio."""
import argparse
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client
from base64_filter import MAIN, SOLVER, changes

THRESHOLD = "d86c1568-fbfc-4dc9-b0a2-1975497ec570"
ALTERNATE = "d86c1568-fbfc-4dc9-b0a2-1975497ec571"
READING = "d86c1568-fbfc-4dc9-b0a2-1975497ec574"

def threshold_changes():
    yield {"op": "graph.create", "args": {
        "id": READING, "kind": "function", "name": "Read measurement",
        "payload": {"interface": {"params": ["i64"], "result": "i64"},
                    "effects": [], "body": ["arg", 0]}}}
    for key, name, operator, expected in (
        (THRESHOLD, "Threshold reached", "ge", True),
        (ALTERNATE, "Threshold exceeded", "gt", False),
        ("d86c1568-fbfc-4dc9-b0a2-1975497ec575", "Threshold equivalent", "ge", True),
    ):
        yield {"op": "graph.create", "args": {
            "id": key, "kind": "function", "name": name,
            "payload": {"interface": {"params": ["i64", "i64"], "result": "bool"},
                        "effects": [], "body": [operator, ["call", READING, ["arg", 0]], ["arg", 1]]}}}
        yield {"op": "graph.add_test", "args": {
            "id": key[:-1] + {"0": "2", "1": "3", "5": "6"}[key[-1]], "subject": key,
            "suite": "integration", "args": [7, 7], "expected": expected,
        }}

def run(binary, db):
    with Client(binary / "graph-mcp", db, "--structured-only", "--allow-spec-changes",
                "--no-mutation-testing", "--policy", "release", "-O2", *SOLVER) as client:
        call = client.call
        tools = {row["name"]: row for row in client.rpc("tools/list", {})["tools"]}
        assert "graph.workflow" in tools and "graph.context" in tools
        overview = call("workflow", intent="overview")
        assert set(overview["intents"]) == {
            "overview", "discover", "specify", "implement", "modify", "repair", "impact", "verify",
            "optimize", "release"}
        assert call("workflow", intent="discover")["missing"] == ["snapshot or tx"]
        assert call("workflow", intent="repair")["missing"] == ["tx", "revision"]
        assert call("workflow", intent="unknown", error=True)["error"] == "field"
        draft = call("begin")
        pin = {"tx": draft["tx"], "revision": draft["snapshot"]}
        proposal = call("workflow", intent="implement", changes=[*changes(), *threshold_changes()], **pin)
        assert proposal["status"] == "preview"
        call("stage_review", tx=draft["tx"], review=proposal["preview"]["review"])
        commit = call("commit", tx=draft["tx"])
        revision = {"snapshot": commit["committed"], "revision": commit["snapshot"]}
        example = {
            "args": [], "input": {"hex": "fbff"}, "expected": 4, "expected_output": "+/8="
        }
        request = {
            "name": "main", "interface": {"params": [], "result": "i64"},
            "effects": ["input", "output"],
        }
        discovered = call("workflow", intent="discover", request=request,
                          examples=[example], **revision)
        assert discovered["status"] == "reused" and discovered["id"] == MAIN, discovered
        threshold = call("workflow", intent="discover", **revision,
                         request={"name": "Threshold reached",
                                  "interface": {"params": ["i64", "i64"], "result": "bool"},
                                  "effects": []},
                         examples=[{"args": [7, 7], "expected": True}])
        assert threshold["status"] == "reused" and threshold["id"] == THRESHOLD
        impact = call("workflow", intent="impact", id=READING, **revision)
        assert any(row["id"] == THRESHOLD for row in impact["report"]["items"])
        assert "proposal" in call("workflow", intent="specify", id=READING, **revision)
        variant = call("workflow", intent="modify", **revision, changes=[{
            "op": "graph.mutate", "args": {"id": READING, "body": ["add", ["arg", 0], 0]}}])
        assert variant["status"] == "preview"
        profile = call("profile", snapshot=revision["snapshot"], id=READING, inputs=[[3], [9]],
                       request={"specialize": False, "repetitions": 128})
        optimized = call("workflow", intent="optimize", id=READING, **revision,
                         request={"profile": profile["profile"], "digest": profile["digest"]})
        assert optimized["report"]["status"] == "unchanged"
        claim = call("claim", id=THRESHOLD, owner="review-demo", request_id="threshold-1",
                     if_base=revision["snapshot"], ttl_ms=30_000)
        work = call("work", snapshot=revision["snapshot"], ids=[MAIN, THRESHOLD])
        assert len(work["groups"]) == 2 and any(x.get("owner") == "review-demo" for x in work["items"])
        call("claim_release", id=THRESHOLD, owner="review-demo", claim=claim["claim"])
        incompatible = dict(example, expected_output="-_8=")
        reject = call("workflow", intent="discover", request=request,
                      examples=[incompatible], **revision)
        assert reject["status"] == "no_match", reject
        assert call("verify_stage", stage="release", **revision)["status"] == "pending"
        release_before = call("verify_stage", stage="release", run=True, **revision)
        assert release_before["status"] in {"executed", "reused"}, release_before
        retry = call("begin")
        test_pin = {"tx": retry["tx"], "revision": retry["snapshot"]}
        plan = call("workflow", intent="implement", request=request, examples=[example], **test_pin)
        replay = call("workflow", intent="implement", request=request, examples=[example], **test_pin)
        assert replay["preview"]["review"] == plan["preview"]["review"]
        staged = call("stage_review", tx=retry["tx"], review=replay["preview"]["review"])
        stale = call("workflow", intent="verify", **test_pin, error=True)
        assert stale["error"] == "conflict", stale
        verification = call("workflow", intent="verify", tx=retry["tx"], revision=staged["snapshot"])
        assert verification["report"]["ok"]
        commit = call("commit", tx=retry["tx"])
        previous = revision
        revision = {"snapshot": commit["committed"], "revision": commit["snapshot"]}
        stale_release = call("verify_stage", stage="release", run=True, snapshot=revision["snapshot"],
                             revision=previous["revision"])
        assert stale_release["status"] == "stale" and "observation" not in stale_release
        assert call("workflow", intent="release", id=MAIN, snapshot=revision["snapshot"],
                    revision=previous["revision"], error=True)["error"] == "conflict"
        assert call("workflow", intent="release", id=MAIN, **revision)["status"] == "review"
        reusable = call("workflow", intent="implement", request=request, examples=[example], **revision)
        assert reusable["status"] == "reused" and reusable["id"] == MAIN
        context = dict(task="Check Base64 contract and expected output", ids=[MAIN],
                       snapshot=commit["committed"], budget=1500, tokenizer="unavailable-example")
        page = call("context", **context)
        client.send({"jsonrpc": "2.0", "id": "request-id-" * 8, "method": "tools/call",
                     "params": {"name": "graph.context", "arguments": context}})
        assert json.loads(client.process.stdout.readline())["error"]["code"] == -32602
        assert page["accounted"] <= 1500 and page["accounting"] == "utf8_bytes_mcp"
        assert call("context", **context) == page
        if page.get("next"):
            assert call("context", **context, cursor=page["next"]) != page
            assert call("context", **dict(context, task="different"), cursor=page["next"],
                        error=True)["error"] == "conflict"
            offset, tag = page["next"].split(".")
            assert call("context", **context, cursor=f"{int(offset)+1}.{tag}",
                        error=True)["error"] == "conflict"
        environment = call("budget", id=THRESHOLD)["environment"]
    policy_path = db.with_suffix(".policy.json")
    policy_path.write_text(json.dumps({
        "format": "graphc.policy/3", "require": ["integration_tests_passed", "reproducible_artifact"],
        "budgets": [{"format": "graphc.engineering-budget/1", "id": THRESHOLD,
                     "mode": "required", "environment": environment, "allowed_effects": [],
                     "workload": {"rows": [[7, 7], [9, 7]], "samples": 3},
                     "limits": {"deterministic": True}}],
    }))
    with Client(binary / "graph-mcp", db, "--structured-only", "--no-mutation-testing",
                "--policy-file", policy_path, "--experiments", db.with_suffix(".experiments.sqlite"),
                "-O2", *SOLVER) as client:
        call = client.call
        budget = call("budget", id=THRESHOLD, snapshot=revision["snapshot"])["checks"][0]
        assert budget["status"] == "passed", budget
        attempt = call("experiment", action="start", id=THRESHOLD, candidate=ALTERNATE,
                       snapshot=revision["snapshot"], budget_id=budget["rule"])
        outcome = call("experiment", action="advance", attempt=attempt["attempt"])
        assert outcome["status"] == "inconclusive" and not outcome["changes"], outcome
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "studio"))
    from studio import Studio
    studio = Studio(binary / "graph-mcp", db, ("-O2", "--policy-file", policy_path, *SOLVER))
    try:
        shown = studio.dispatch("load", {"text": "main"})
        assert any(row["id"] == MAIN for row in shown["graph"]["items"])
        detail = studio.dispatch("inspect", {"version": shown["version"], "id": MAIN})
        assert any(row["status"] == "passed" for row in detail["evidence"]["items"]), detail
    finally:
        studio.close()
    print(json.dumps({"snapshot": commit["snapshot"], "commit": commit["committed"],
                          "entry": MAIN, "context_accounted": page["accounted"]}))

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--db", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(args.bin.resolve(), args.db or Path(work) / "workflows.sqlite")
