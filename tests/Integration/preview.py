"""Inspect a proposed batch, bind the review and compare it with real invalidation."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

cli, mcp, examples = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client

program = json.loads((examples / "release.json").read_text())
inc, twice, unit, integration, law, caller_law = [row["args"]["id"] for row in program["changes"]]
replacement = ["sub", ["arg", 0], -1]
edit = [{"op": "graph.mutate", "args": {"id": inc, "body": replacement}}]
options = ["--policy", "critical", "-O2"]


def run(cmd, db, payload, *flags, code=0):
    proc = subprocess.run(
        [cli, cmd, db, *options, *flags],
        input=json.dumps(payload),
        check=False,
        capture_output=True,
        text=True,
        timeout=90,
    )
    assert proc.returncode == code, (cmd, proc.stdout[:1500], proc.stderr[:1500])
    return json.loads(proc.stderr if code == 1 else proc.stdout)


def preview(db, data, *flags):
    report = run("preview", db, data, *flags)
    assert not report["staged"] and "committed" not in report and "commit" not in report
    for name in ("compilation_executions", "solver_checks", "test_executions", "jit_links"):
        assert report["staging_stats"][name] == 0
    return report


def command_line(db):
    seed = preview(db, program)
    assert seed["impact"]["compile_candidates"] == 2
    assert seed["impact"]["objects"]["absent"] == 2
    assert seed["total"] == 6 and seed["impact"]["bindings"] == 6
    wrong = run("apply", db, {**program, "if_review": "f" * 64}, code=1)
    assert wrong["error"] == "conflict"
    committed = run("apply", db, {**program, "if_base": seed["base"], "if_review": seed["review"]})
    assert committed["snapshot"] == seed["snapshot"] and committed["ok"]
    assert committed["staging_stats"]["query_executions"] == 0
    proposal = {"changes": edit, "if_base": committed["committed"]}
    plan = preview(db, proposal)
    assert plan["before"] == seed["snapshot"] and plan["base"] == committed["committed"]
    impact = plan["impact"]
    assert impact["compile_candidates"] == 1 and impact["objects"]["stale"] == 1
    assert impact["evidence_invalidated"] == {"test": 2, "contract": 2, "proof": 0}
    assert impact["bindings"] == 1 and impact["possible_weakenings"] == 0
    assert {row["id"] for row in plan["items"]} == {inc, unit, integration, law, caller_law}
    assert all(
        "evidence_invalidated" in row["changes"] for row in plan["items"] if row["id"] != inc
    )
    assert run("preview", db, {**proposal, "if_base": seed["base"]}, code=1)["error"] == "conflict"
    wrong = [{"op": "graph.mutate", "args": {"id": inc, "body": 0}}]
    assert (
        run("apply", db, {"changes": wrong, "if_review": plan["review"]}, code=1)["error"]
        == "conflict"
    )
    applied = run("apply", db, {**proposal, "if_review": plan["review"]})
    assert applied["ok"] and applied["snapshot"] == plan["snapshot"]
    stats = applied["stats"]
    # Revalidating the leaf restores the prior contract and makes the
    # caller's evidence reusable. The actual solver count can be smaller.
    assert stats["solver_checks"] == 1 and stats["compilation_executions"] == 1
    assert stats["test_executions"] == 2
    assert (
        run("apply", db, {"changes": edit, "if_review": plan["review"]}, code=1)["error"]
        == "conflict"
    )

    original = program["changes"][0]["args"]["payload"]["body"]
    restore = {"changes": [{"op": "graph.mutate", "args": {"id": inc, "body": original}}]}
    reuse = preview(db, restore)
    assert reuse["impact"]["objects"]["current"] == 1
    assert reuse["impact"]["evidence_established"] == {"test": 2, "contract": 1, "proof": 0}
    reset = run("apply", db, {**restore, "if_review": reuse["review"]})
    assert reset["snapshot"] == seed["snapshot"] and reset["stats"]["query_executions"] == 0
    assert (
        run("apply", db, {"changes": edit, "if_review": plan["review"]}, code=1)["error"]
        == "conflict"
    )
    return reset["committed"]


def interactive(db, base):
    with Client(mcp, db, *options, "--structured-only") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        additions = [{"op": "graph.add_test", "args": {"subject": inc, "args": [3], "expected": 4}}]
        plan = call("preview", tx=tx, changes=additions, if_base=base)
        assert plan["impact"]["compile_candidates"] == 0 and not plan["staged"]
        new = plan["generated"][0]
        assert new["index"] == 0 and new["id"] == plan["items"][0]["id"]
        assert call("diff", tx=tx)["total"] == 0
        pin = plan["review"]
        assert (
            call("batch", tx=tx, changes=additions, if_review=pin, error=True)["error"] == "review"
        )
        additions[0]["args"]["id"] = new["id"]
        another = call("preview", changes=additions, if_review=pin)
        assert "generated" not in another and another["snapshot"] == plan["snapshot"]
        assert (
            call("batch", tx=tx, changes=additions, if_review=pin)["snapshot"] == plan["snapshot"]
        )
        before = call("diff", tx=tx)
        assert before["total"] == 1 and before["items"] == plan["items"]
        assert call("preview", changes=edit, tx=tx, branch="main", error=True)["error"] == "view"
        deletion = [{"op": "graph.remove", "args": {"id": unit}}]
        assert call("preview", tx=tx, changes=deletion, error=True)["error"] == "protected"
        bad = [{"op": "graph.mutate", "args": {"id": inc, "body": True}}]
        assert call("preview", tx=tx, changes=bad, error=True)["error"] == "type"
        assert call("preview", tx=tx, changes=[], error=True)["error"] == "limit"
        assert call("diff", tx=tx) == before

        head = call("preview", changes=edit, if_base=base)
        page = call("preview", tx=tx, changes=edit, limit=1)
        assert page["before"] == plan["snapshot"] and page["review"] != head["review"]
        audit = page["review"]
        rows = list(page["items"])
        while "next" in page:
            page = call(
                "preview", tx=tx, changes=edit, limit=1, offset=page["next"], if_review=audit
            )
            assert page["review"] == audit and page["impact"] == head["impact"]
            rows += page["items"]
        assert rows == head["items"]
        assert call("diff", tx=tx) == before
        assert (
            call("batch", tx=tx, changes=edit, if_review=head["review"], error=True)["error"]
            == "conflict"
        )
        adopted = call("commit", tx=tx)
        assert adopted["snapshot"] == plan["snapshot"]
        assert adopted["stats"]["test_executions"] == 1
        assert adopted["stats"]["compilation_executions"] == 0
        assert adopted["stats"]["solver_checks"] == 0

        # A preview can predict a stale result but cannot discharge an obligation.
        breaking = [{"op": "graph.mutate", "args": {"id": inc, "body": 99}}]
        proposed = call("preview", changes=breaking)
        draft = call("begin")["tx"]
        call("batch", tx=draft, changes=breaking, if_review=proposed["review"])
        denied = call("commit", tx=draft, error=True)
        assert not denied["ok"] and "committed" not in denied
        call("abort", tx=draft)
        assert call("history")["head"] == adopted["committed"]

    # A proposal from a specification editor does not grant that access
    # to an implementation editor in another process.
    spec = preview(db, {"changes": deletion}, "--allow-spec-changes")
    assert spec["impact"]["possible_weakenings"] == 1
    assert spec["impact"]["evidence_invalidated"]["test"] == 1
    assert "obligation_removed" in spec["items"][0]["changes"]
    denied = run("apply", db, {"changes": deletion, "if_review": spec["review"]}, code=1)
    assert denied["error"] == "protected"


def assertion_review(db):
    arg = ["arg", 0]

    def declare(name, result, body):
        payload = {"interface": {"params": ["i64"], "result": result}, "effects": [], "body": body}
        return {
            "op": "graph.create",
            "args": {"kind": "function", "id": "$" + name, "payload": payload},
        }

    with Client(mcp, db, "--structured-only", "--allow-spec-changes") as session:
        call = session.call
        tx = call("begin")["tx"]
        initial = [
            declare("allowed", "bool", ["lt", arg, 10]),
            declare("check", "bool", ["call", "$allowed", arg]),
            declare("guarded", "i64", ["assert", ["call", "$check", arg], arg]),
        ]
        ids = call("batch", tx=tx, changes=initial)["refs"]
        head = call("commit", tx=tx)["committed"]
        call("branch", name="rules")
        draft = call("begin", branch="rules")["tx"]
        changes = [{"op": "graph.mutate", "args": {"id": ids["allowed"], "body": True}}]
        plan = call("preview", tx=draft, changes=changes)
        assert plan["impact"]["possible_weakenings"] == 1
        assert plan["items"][0]["id"] == ids["allowed"]
        assert "assertion_dependency" in plan["items"][0]["changes"]
        assert plan["items"][0]["possible_weakening"]
        call("stage_review", tx=draft, review=plan["review"])
        approved = call("commit", tx=draft)["committed"]
        assert call("execute", branch="rules", id=ids["guarded"], args=[15])["result"] == 15

    with Client(mcp, db, "--structured-only") as session:
        call = session.call
        draft = call("begin")["tx"]
        for method, params in [
            ("preview", {"changes": changes}),
            ("batch", {"changes": changes}),
            ("merge", {"source": "rules", "if_source": approved}),
        ]:
            denied = call(method, tx=draft, error=True, **params)
            assert denied["error"] == "protected" and denied["node"] == ids["allowed"]
            assert call("diff", tx=draft)["total"] == 0
        call("abort", tx=draft)
        assert call("history")["head"] == head
        assert call("execute", id=ids["guarded"], args=[15], error=True)["error"] == "assertion"


def proof_reference(db):
    seed = json.loads((examples / "increment.json").read_text())
    proof_id = "10000000-0000-4000-8000-000000000004"
    contract_id = seed["changes"][2]["args"]["id"]

    def proof(reference):
        return {"op": "graph.create", "args": {
            "id": proof_id, "kind": "proof", "payload": {"contract": reference}}}

    def proposal(reference):
        return {"changes": [*seed["changes"], proof(reference)]}

    rejected = run("preview", db, proposal("increment"), code=1)
    assert rejected["error"] == "identity" and rejected["node"] == proof_id, rejected
    assert "payload.contract" in rejected["message"]
    assert "contract UUID or $name" in rejected["message"]
    rejected_apply = run("apply", db, proposal("increment"), code=1)
    assert rejected_apply["error"] == "identity" and rejected_apply["node"] == proof_id
    assert "committed" not in rejected_apply
    unknown = run("preview", db, proposal("$missing"), code=1)
    assert unknown["error"] == "reference"
    with Client(mcp, db, "--structured-only") as client:
        bad = client.call("preview", error=True, **proposal("increment"))
        assert bad["error"] == "identity" and bad["node"] == proof_id
        assert "payload.contract" in bad["message"]
        assert "contract UUID or $name" in bad["message"]

    # The same proof works with both supported reference representations.
    valid = preview(db, proposal(contract_id))
    named = json.loads(json.dumps(seed))
    named["changes"][2]["args"]["id"] = "$rule"
    named["changes"].append(proof("$rule"))
    named["refs"] = {"rule": contract_id}
    resolved = preview(db, named)
    assert valid["snapshot"] == resolved["snapshot"]
    applied = run("apply", db, {**proposal(contract_id), "if_review": valid["review"]})
    assert applied["ok"] and applied["snapshot"] == valid["snapshot"]


def literal_diagnostics(db):
    """Test improved mismatched integer literal diagnostics and typed workflow."""
    with Client(mcp, db, "--structured-only", "--allow-spec-changes") as session:
        call = session.call
        tx = call("begin")["tx"]

        # Test i32->bool function with eq(arg0, 1) - bare literal mismatch
        bare_changes = [{
            "op": "graph.create",
            "args": {
                "kind": "function",
                "id": "$bare_eq",
                "payload": {
                    "interface": {"params": ["i32"], "result": "bool"},
                    "effects": [],
                    "body": ["eq", ["arg", 0], 1]
                }
            }
        }]

        bare_preview = call("preview", tx=tx, changes=bare_changes, error=True)
        assert bare_preview["error"] == "type"
        assert "mismatched operand types for eq" in bare_preview["message"]
        assert "i32" in bare_preview["message"]
        assert "i64" in bare_preview["message"]
        assert 'use ["literal", "i32",' in bare_preview["message"]

        # Test eq(1, arg0) - reversed operand order
        reversed_changes = [{
            "op": "graph.create",
            "args": {
                "kind": "function",
                "id": "$reversed_eq",
                "payload": {
                    "interface": {"params": ["i32"], "result": "bool"},
                    "effects": [],
                    "body": ["eq", 1, ["arg", 0]]
                }
            }
        }]

        reversed_preview = call("preview", tx=tx, changes=reversed_changes, error=True)
        assert reversed_preview["error"] == "type"
        assert 'use ["literal", "i32",' in reversed_preview["message"]

        # Test eq(true, 1) - bool vs bare int should NOT have literal hint
        bool_changes = [{
            "op": "graph.create",
            "args": {
                "kind": "function",
                "id": "$bool_eq",
                "payload": {
                    "interface": {"params": ["i32"], "result": "bool"},
                    "effects": [],
                    "body": ["eq", True, 1]
                }
            }
        }]

        bool_preview = call("preview", tx=tx, changes=bool_changes, error=True)
        assert bool_preview["error"] == "type"
        assert 'use ["literal",' not in bool_preview["message"]

        # Test if condition with i32 (not bool) - should not have literal hint
        if_changes = [{
            "op": "graph.create",
            "args": {
                "kind": "function",
                "id": "$if_i32",
                "payload": {
                    "interface": {"params": ["i32"], "result": "i32"},
                    "effects": [],
                    "body": ["if", ["arg", 0], 1, 2]
                }
            }
        }]

        if_preview = call("preview", tx=tx, changes=if_changes, error=True)
        assert if_preview["error"] == "type"
        assert "if requires a bool condition" in if_preview["message"]
        assert 'use ["literal",' not in if_preview["message"]

        # Test if branches with i32 vs bare 2 - should not have literal hint
        if_branch_changes = [{
            "op": "graph.create",
            "args": {
                "kind": "function",
                "id": "$if_branches",
                "payload": {
                    "interface": {"params": ["i32"], "result": "i32"},
                    "effects": [],
                    "body": ["if", True, ["literal", "i32", 1], 2]
                }
            }
        }]

        if_branch_preview = call("preview", tx=tx, changes=if_branch_changes, error=True)
        assert if_branch_preview["error"] == "type"
        assert "if branches must match" in if_branch_preview["message"]
        assert 'use ["literal",' not in if_branch_preview["message"]

        # Verify rejected previews leave empty diff
        assert call("diff", tx=tx)["total"] == 0

        # Test typed literal workflow: preview -> stage_review -> execute
        typed_changes = [{
            "op": "graph.create",
            "args": {
                "kind": "function",
                "id": "$typed_eq",
                "payload": {
                    "interface": {"params": ["i32"], "result": "bool"},
                    "effects": [],
                    "body": ["eq", ["arg", 0], ["literal", "i32", 1]]
                }
            }
        }, {
            "op": "graph.add_test",
            "args": {
                "subject": "$typed_eq",
                "args": [1],
                "expected": True
            }
        }]

        typed_preview = call("preview", tx=tx, changes=typed_changes)
        assert typed_preview["impact"]["compile_candidates"] >= 1

        staged = call("stage_review", tx=tx, review=typed_preview["review"])
        assert staged["staged"]

        committed = call("commit", tx=tx)
        assert committed["stats"]["test_executions"] == 1

        # Execute the function with test inputs (no tx - commit closes the transaction)
        r1 = call("execute", id=typed_preview["refs"]["typed_eq"], args=[1])
        assert r1["result"] is True
        r2 = call("execute", id=typed_preview["refs"]["typed_eq"], args=[2])
        assert r2["result"] is False


with tempfile.TemporaryDirectory() as work:
    proof_reference(Path(work) / "proof-reference.sqlite")
    assertion_review(Path(work) / "guard.sqlite")
    literal_diagnostics(Path(work) / "literal.sqlite")
    database = Path(work) / "preview.sqlite"
    interactive(database, command_line(database))
    print(json.dumps({"preview": True, "review_bound": True, "red_green": True}))
