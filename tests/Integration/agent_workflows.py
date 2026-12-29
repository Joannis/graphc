"""Exercise a typed, offline reuse and review workflow over MCP stdio."""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples"))
sys.path.insert(0, str(ROOT / "benchmarks" / "compact_mcp"))
from agent import Client
from base64_filter import MAIN, SOLVER, changes
from reuse import (BASE64, BASE64_BYTES, BASE64_BYTES_EXAMPLE, MEMORY, MINIMUM,
                   SELECTION_REPLY, revision_hex)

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

def compact_workflow(binary, project):
    initialized = subprocess.run([binary / "graphc", "init", project, "--jobs", "3"],
                                 capture_output=True, timeout=180, text=True)
    assert initialized.returncode == 0, (initialized.stdout, initialized.stderr)
    seed = json.loads(initialized.stdout)
    assert seed["verification"]["ok"], seed
    db = project / ".graphc" / "graph.sqlite"
    lock = json.loads((db.parent / "graphc.lock").read_text())
    assert lock["packages"]["std.encoding"]["manifest"]["version"] == "3.1.0", lock
    flags = ("--structured-only", "--no-mutation-testing", "--allow-spec-changes")
    with Client(binary / "graph-mcp", db, *flags) as client:
        call = client.call
        pin = {"snapshot": seed["commit"]}
        example = {"args": [{"hex": "fbff"}], "expected": "+/8="}
        typed = {"intent": "discover", "request": BASE64, "examples": [example], **pin}
        reused = call("workflow", **typed)
        legacy = call("workflow", **dict(typed, request={"semantic": dict(BASE64, effects=MEMORY)}))
        assert reused["status"] == "reused" and reused["id"] == legacy["id"], (reused, legacy)
        assert reused["revision"] == legacy["revision"] and reused["evidence"] == "known_answers"
        assert call("workflow", **typed) == reused
        assert len(json.dumps(reused).encode()) < 3072
        wrong = call("workflow", **dict(typed, examples=[dict(example, expected="-_8=")]))
        assert wrong["status"] == "no_match" and "known_answer_mismatch" in str(wrong), wrong
        wrong_type = call("workflow", **dict(typed, request=dict(BASE64, input="string")))
        assert wrong_type["status"] == "no_match", wrong_type
        no_match = call("workflow", **dict(typed, request=dict(BASE64, capability="encoding.clueless")))
        assert no_match["status"] == "no_match" and "id" not in no_match, no_match
        denied = call("workflow", **dict(typed, request=dict(BASE64, effects=[])))
        assert denied["status"] == "no_match" and "forbidden_effect" in str(denied), denied
        readonly = call("workflow", **dict(typed, request=dict(BASE64, effects=["memory.read"])))
        assert readonly["status"] == "no_match" and "forbidden_effect" in str(readonly), readonly
        missing = call("workflow", **dict(typed, request={"capability": "encoding.base64_encode"}))
        assert missing["missing"] == ["input or params", "output"], missing
        evidence = call("workflow", intent="discover", request=BASE64, **pin)
        assert evidence["status"] == "needs_input" and "examples" in str(evidence), evidence
        target = call("workflow", **dict(typed, request=dict(BASE64, target="nonexistent-cpu")))
        assert target["status"] == "unsupported_target", target
        assert call("workflow", **dict(typed, request=dict(BASE64, external="live")),
                    error=True)["error"] == "field"

        bytes_req = dict(BASE64_BYTES, reply=SELECTION_REPLY)
        bytes_typed = dict(typed, request=bytes_req, examples=[BASE64_BYTES_EXAMPLE])
        selected_bytes = call("workflow", **bytes_typed)
        legacy_bytes = call("workflow", **dict(bytes_typed, request=BASE64_BYTES))
        assert set(selected_bytes) == {"status", "id", "revision", "evidence"}, selected_bytes
        assert selected_bytes["status"] == "reused"
        assert selected_bytes["id"] == legacy_bytes["id"] != reused["id"]
        assert selected_bytes["evidence"] == legacy_bytes["evidence"] == "known_answers"
        assert revision_hex(selected_bytes, "selection") == legacy_bytes["revision"]
        assert call("workflow", **bytes_typed) == selected_bytes
        consumer = call("begin")
        assert consumer["base"] == pin["snapshot"]
        wrapper = call("create", tx=consumer["tx"], kind="function", payload={
            "interface": {"params": [{"view": "bytes"}], "result": "bytes"},
            "effects": ["memory"], "body": ["call", selected_bytes["id"], ["arg", 0]]})
        observed = call("execute", tx=consumer["tx"], id=wrapper["id"],
                        args=BASE64_BYTES_EXAMPLE["args"])
        assert observed["result"] == BASE64_BYTES_EXAMPLE["expected"]
        inline = dict(action="inline", target=selected_bytes["id"], id=wrapper["id"], expect=1,
                      if_revision=revision_hex(selected_bytes, "selection"))
        refactor = call("refactor", tx=consumer["tx"], steps=[inline], summary_only=True,
                        verify=False)
        assert refactor["change_count"] == 1 and refactor["review"], refactor
        conflict = call("refactor", tx=consumer["tx"], error=True,
                        steps=[dict(inline, if_revision="0" * 64)])
        assert conflict["error"] == "conflict", conflict
        call("abort", tx=consumer["tx"])
        package_bytes = call("stdlib.describe", **pin,
                             request={"capability": bytes_req["capability"]})["items"][0]
        assert package_bytes["subject"] == selected_bytes["id"] and package_bytes["direct"]
        assert package_bytes["package"] == "std.encoding", package_bytes
        wrong_bytes = dict(BASE64_BYTES_EXAMPLE, expected={"hex": "2d5f383d"})
        rejected = call("workflow", **dict(bytes_typed, examples=[wrong_bytes]))
        assert rejected["status"] == "no_match" and rejected["format"] == "graphc.workflow/1"
        assert "known_answer_mismatch" in str(rejected), rejected
        forbidden = call("workflow", **dict(bytes_typed, request=dict(bytes_req, effects=[])))
        assert forbidden["status"] == "no_match" and "forbidden_effect" in str(forbidden)
        bad_reply = call("workflow", **dict(bytes_typed, request=dict(bytes_req, reply="selection/0")),
                         error=True)
        assert bad_reply["error"] == "field", bad_reply

        reader = call("stdlib.describe", **pin, request={"capability": "io.read_at"})["items"][0]
        read_request = {"capability": reader["key"], "params": reader["signature"]["params"],
                        "output": reader["signature"]["result"], "effects": reader["effects"]}
        rejected_io = call("workflow", intent="discover", request=read_request,
                           examples=[{"args": [0, 0, {"hex": ""}], "expected": {"ok": 0}}], **pin)
        assert rejected_io["status"] == "no_match", rejected_io
        assert "external_permission_required" in str(rejected_io), rejected_io

        args = [["arg", i] for i in range(2)]
        min_body = ["if", ["le", *args], *args]
        min_law = ["eq", ["result"], min_body]
        minimum = dict(MINIMUM, ensures=min_law, evidence=["formal_proof"])
        arithmetic = call("workflow", intent="discover", request=minimum, **pin)
        assert arithmetic["status"] == "reused" and arithmetic["evidence"] == "checked_contract", arithmetic
        selected_min = call("workflow", intent="discover", **pin,
                            request=dict(minimum, reply=SELECTION_REPLY))
        assert selected_min["id"] == arithmetic["id"]
        assert selected_min["evidence"] == arithmetic["evidence"]
        assert revision_hex(selected_min, "selection") == arithmetic["revision"]
        assert call("execute", id=arithmetic["id"], args=[11, -8], **pin)["result"] == -8

        package = call("stdlib.describe", **pin, request={"capability": "math.min"},
                       verbose=True)["items"][0]
        capability = package["records"][0]["payload"]
        local = call("begin")
        local_id = call("create", tx=local["tx"], kind="function", name="Local signed minimum",
                        payload={"interface": {"params": ["i64", "i64"], "result": "i64"},
                                 "effects": [], "body": min_body})["id"]
        call("create", tx=local["tx"], kind="contract",
             payload={"subject": local_id, "contract": {
                 "requires": True, "ensures": min_law, "assumptions": []}})
        call("add_test", tx=local["tx"], subject=local_id, args=[3, -9], expected=-9)
        registration = call("stdlib.propose", tx=local["tx"], request={
            "subject": local_id,
            "description": {"key": capability["key"], "description": capability["description"],
                            "capability_version": capability["version"],
                            "terms": capability["terms"], "variant": "local"}
        })
        assert registration["accepted"], registration
        staged_local = call("batch", tx=local["tx"], changes=registration["changes"])
        local_match = call("workflow", intent="discover", request=minimum,
                           tx=local["tx"], revision=staged_local["snapshot"])
        assert local_match["status"] == "reused" and local_match["id"] == local_id, local_match
        package_match = call("workflow", intent="discover", request=minimum, id=package["id"],
                             tx=local["tx"], revision=staged_local["snapshot"])
        assert package_match["id"] == arithmetic["id"], package_match
        call("abort", tx=local["tx"])

        vectors = {"array": "i32", "length": 3}
        sorting = {"capability": "collection.sort", "input": vectors, "output": vectors,
                   "ensures": ["sorted", "permutation"], "constraints": {"allocations": 0},
                   "evidence": ["formal_proof"]}
        choices = call("workflow", intent="discover", request=sorting, **pin)
        assert choices["status"] == "ambiguous" and len(choices["candidates"]) == 2, choices
        assert choices == call("workflow", intent="discover", request=sorting, **pin)
        assert choices == call("workflow", intent="discover", **pin,
                               request=dict(sorting, reply=SELECTION_REPLY))
        for selected in choices["candidates"]:
            chosen = call("workflow", intent="discover", request=sorting, id=selected, **pin)
            assert chosen["status"] == "reused" and chosen["id"] == selected, chosen

        draft = call("begin")
        draft_pin = {"tx": draft["tx"], "revision": draft["snapshot"]}
        proposal = call("workflow", **dict(typed, intent="implement", **draft_pin), error=True)
        assert proposal["error"] == "view", proposal
        base = dict(intent="implement", request=BASE64, **draft_pin)
        present = call("workflow", **base,
                       examples=[{"args": [{"hex": "666f6f"}], "expected": "Zm9v"}])
        assert present["status"] == "reused", present
        first = call("workflow", **base, examples=[example])
        second = call("workflow", **base, examples=[example, example])
        assert first["status"] == "preview" and first == second, (first, second)
        assert len(first["preview"]["tests"]) == 1, first
        assert not call("diff", tx=draft["tx"])["items"]
        staged = call("stage_review", tx=draft["tx"], review=first["preview"]["review"])
        assert staged["staged"] and staged["change_count"] == 1, staged
        assert call("workflow", **base, examples=[example], error=True)["error"] == "conflict"
        current = call("workflow", **dict(base, revision=staged["snapshot"]), examples=[example])
        assert current["status"] == "reused" and "preview" not in current, current
        call("abort", tx=draft["tx"])
        draft = call("begin")
        base = dict(intent="implement", tx=draft["tx"], revision=draft["snapshot"],
                    examples=[BASE64_BYTES_EXAMPLE])
        full = call("workflow", **base, request=BASE64_BYTES)
        projected = call("workflow", **base, request=bytes_req)
        assert full == projected and projected["status"] == "preview", projected
        staged = call("stage_review", tx=draft["tx"], review=projected["preview"]["review"])
        assert staged["staged"] and staged["change_count"] == 1, staged
        current = call("workflow", **dict(base, revision=staged["snapshot"]), request=bytes_req)
        assert current == selected_bytes, current
        call("abort", tx=draft["tx"])
        head = call("history")["head"]
        assert head == seed["commit"], head

    with Client(binary / "graph-mcp", db, *flags, "--no-cache") as fresh:
        assert fresh.call("workflow", **typed) == reused
        assert fresh.call("workflow", **bytes_typed) == selected_bytes
        assert fresh.call("workflow", intent="discover", request=minimum, **pin) == arithmetic
    with Client(binary / "graph-mcp", db, *flags, "--policy", "tested") as tested:
        assert tested.call("workflow", **bytes_typed) == dict(selected_bytes, launch_policy="tested")
    with Client(binary / "graph-mcp", db, "--structured-only",
                "--tools", "graph.workflow,stdlib.find") as limited:
        blocked = limited.call("workflow", **typed, error=True)
        assert blocked["error"] == "operation", blocked
        blocked = limited.call("workflow", **bytes_typed, error=True)
        assert blocked["error"] == "operation", blocked
    with Client(binary / "graph-mcp", db, "--structured-only", "--tools", "graph.workflow") as limited:
        blocked = limited.call("workflow", **typed, error=True)
        assert blocked["error"] == "operation", blocked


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
    parser.add_argument("--compact-only", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        binary = args.bin.resolve()
        compact_workflow(binary, Path(work) / "compact")
        if not args.compact_only:
            run(binary, args.db or Path(work) / "workflows.sqlite")
