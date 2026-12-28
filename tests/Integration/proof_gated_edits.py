"""Compare ordinary and proof-gated authoring through the MCP server."""

import json
import sys
import tempfile
from pathlib import Path

mcp, examples, *baseline = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client

program = json.loads((examples / "release.json").read_text())["changes"]
inc, twice, _, _, law, caller_law = [step["args"]["id"] for step in program]
local = ["local", 0]
oversized = ["add", local, 1]
for _ in range(3):
    oversized = ["fold", 64, 64, 0, oversized]
equivalent = ["sub", ["arg", 0], -1]


def mutate(body):
    return {"op": "graph.mutate", "args": {"id": inc, "body": body}}


def connect(binary, db, *flags):
    return Client(binary, db, "--structured-only", "--no-mutation-testing", *flags)


def seed(db, binary=mcp):
    with connect(binary, db) as client:
        tx = client.call("begin")["tx"]
        client.call("batch", tx=tx, changes=program)
        return client.call("commit", tx=tx)["committed"]


def blocked(result, before, *, obligation=law):
    assert not result["ok"] and not result["staged"], result
    assert result["snapshot"] == before["snapshot"], result
    assert result["candidate"] != result["snapshot"], result
    gate = result["proof_gate"]
    assert gate["failure"]["obligation"] == obligation, gate
    assert gate["stats"]["test_executions"] == 0, gate
    return gate


def compare(binary, db, gated):
    head = seed(db, binary)
    flags = ["--proof-gated-edits"] if gated else []
    with connect(binary, db, *flags) as client:
        call = client.call
        if not baseline or gated:
            assert call("describe", topic="policy")["proof_gated_edits"] == gated
        tx = call("begin")["tx"]
        before = call("diff", tx=tx)
        plan = call("preview", tx=tx, changes=[mutate(oversized)])
        assert plan["staging_stats"]["solver_checks"] == 0, plan
        staged = call("stage_review", tx=tx, review=plan["review"], error=gated)
        if gated:
            gate = blocked(staged, before)
            assert gate["stats"]["solver_checks"] == 0, gate
            failure = gate["failure"]
            assert call("diff", tx=tx) == before
            # A rejected review can still be replayed and yields the same failure.
            retry = call("stage_review", tx=tx, review=plan["review"], error=True)
            assert blocked(retry, before)["failure"] == failure
        else:
            assert staged["staged"] and call("diff", tx=tx)["total"] > 0
            commit = call("commit", tx=tx, error=True)
            assert commit["stats"]["solver_checks"] == 0, commit
            failure = next(row for row in commit["results"] if row["obligation"] == law)
        assert failure["status"] == "unsupported", failure
        assert failure["details"]["reason"] == "expanded formula exceeds 65536 slots", failure
        assert call("history")["head"] == head

        # A good edit recovers in the same draft and moves the solver work.
        staged = call("batch", tx=tx, changes=[mutate(equivalent)])
        stats = staged["proof_gate"]["stats"] if gated else staged["staging_stats"]
        commit = call("commit", tx=tx)
        assert stats["solver_checks"] == int(gated), stats
        if gated:
            assert commit["stats"]["solver_checks"] == 0, commit
        else:
            assert commit["stats"]["solver_checks"] > 0, commit
        assert commit["stats"]["test_executions"] == 2, commit
        return {
            "oversized_rejected_by": "stage_review" if gated else "commit",
            "oversized_draft_changed": not gated,
            "oversized_solver_checks": 0,
            "good_stage_solver_checks": stats["solver_checks"],
            "good_commit_solver_checks": commit["stats"]["solver_checks"],
            "good_commit_tests": commit["stats"]["test_executions"],
        }


def compare_cached_and_fresh(db):
    seed(db)
    reports = []
    solver_checks = []
    for flags in [(), (), ("--no-cache",)]:
        with connect(mcp, db, "--proof-gated-edits", *flags) as client:
            tx = client.call("begin")["tx"]
            staged = client.call("batch", tx=tx, changes=[mutate(equivalent)])
            gate = staged["proof_gate"]
            assert gate["checked"] == 2
            assert gate["stats"]["test_executions"] == 0
            solver_checks.append(gate["stats"]["solver_checks"])
            reports.append(client.call("verify", tx=tx, id=law, verbose=True)["results"])
            client.call("abort", tx=tx)
    assert reports[0] == reports[1] == reports[2], reports
    cold, warm, fresh = solver_checks
    assert cold == 1 and warm == 0 and fresh >= cold, solver_checks
    return dict(zip(("changed", "warm", "cache_disabled"), solver_checks))


def reject_other_entry_points(db):
    seed(db)
    with connect(mcp, db, "--proof-gated-edits", "--allow-spec-changes") as client:
        call = client.call
        tx = call("begin")["tx"]
        renamed = call("mutate", tx=tx, id=inc, name="add one")
        assert renamed["proof_gate"]["checked"] == 0
        before = call("diff", tx=tx)
        failure = blocked(call("mutate", tx=tx, id=inc, body=99, error=True), before)["failure"]
        assert failure["status"] == "disproven"
        assert "location" in failure["details"]["counterexample"]
        steps = [{"action": "replace", "id": inc, "pattern": 1, "replacement": 2}]
        assert blocked(
            call("refactor", tx=tx, steps=steps, preview=False, verify=False, error=True),
            before,
        )["failure"]["status"] == "disproven"
        # A weakening on a leaf proves locally but breaks its unchanged caller.
        payload = {"subject": inc, "contract": {"requires": True, "ensures": True, "assumptions": []}}
        changes = [
            {"op": "graph.mutate", "args": {"id": twice, "name": "new caller name"}},
            {"op": "graph.mutate", "args": {"id": law, "payload": payload}},
        ]
        result = call("batch", tx=tx, changes=changes, error=True)
        failure = blocked(result, before, obligation=caller_law)["failure"]
        assert failure["subject"] == twice and failure["details"]["solver"] == "sat"
        assert call("diff", tx=tx) == before
        call("abort", tx=tx)


def reject_solver_budget(db):
    seed(db)
    with connect(mcp, db) as client:
        call = client.call
        call("branch", name="candidate")
        tx = call("begin", branch="candidate")["tx"]
        call("batch", tx=tx, changes=[mutate(equivalent)])
        call("commit", tx=tx)
    observations = []
    for extra in [(), ("--no-cache",)]:
        with connect(mcp, db, "--proof-gated-edits", "--solver-rlimit", "1", *extra) as client:
            call = client.call
            tx = call("begin")["tx"]
            before = call("diff", tx=tx)
            result = call("merge", tx=tx, source="candidate", error=True)
            gate = blocked(result, before)
            failure = gate["failure"]
            assert failure["status"] == failure["details"]["solver"] == "unknown", failure
            assert gate["stats"]["solver_checks"] == 1, gate
            assert call("diff", tx=tx) == before
            observations.append(failure)
            call("abort", tx=tx)
    assert observations[0] == observations[1], observations
    return observations[0]["details"]["reason"]


def stage_prepared_repair_and_reviewed_merge(db):
    seed(db)
    with connect(mcp, db, "--proof-gated-edits") as client:
        call = client.call
        call("branch", name="candidate")
        draft = call("begin", branch="candidate")
        tx = draft["tx"]
        focus = call("expressions", tx=tx, id=inc, depth=0)["items"][0]["expression_id"]
        prepared = call("workflow", intent="repair", tx=tx, revision=draft["snapshot"], id=inc,
                        request={"expression_id": focus, "body": equivalent})
        assert prepared["status"] == "preview", prepared
        assert call("diff", tx=tx)["snapshot"] == draft["snapshot"]
        stage = call("stage_review", tx=tx, review=prepared["review"])
        assert stage["staged"] and stage["snapshot"] == prepared["candidate"]
        assert stage["proof_gate"]["checked"] == 2
        assert stage["proof_gate"]["stats"]["solver_checks"] == 0
        source = call("commit", tx=tx)["committed"]

        target = call("begin")
        merge = {"tx": target["tx"], "source": "candidate", "if_source": source,
                 "if_base": target["base"], "if_target": target["snapshot"]}
        preview = call("merge_preview", **merge)
        assert preview["staged"] == 0 and preview["candidate"] == prepared["candidate"]
        staged = call("merge_reviewed", **merge, if_review=preview["review"])
        assert staged["staged"] == 1 and staged["verification"]["ok"]
        assert "proof_gate" not in staged
        committed = call("commit", tx=target["tx"])
        assert committed["snapshot"] == prepared["candidate"]
        assert source in call("history", verbose=True)["merge_parents"]


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    summary = {
        "current": compare(baseline[0] if baseline else mcp, root / "current.sqlite", False),
        "gated": compare(mcp, root / "gated.sqlite", True),
        "gate_solver_checks": compare_cached_and_fresh(root / "reuse.sqlite"),
        "solver_budget_failure": reject_solver_budget(root / "budget.sqlite"),
    }
    reject_other_entry_points(root / "entry-points.sqlite")
    stage_prepared_repair_and_reviewed_merge(root / "prepared.sqlite")
    print(json.dumps(summary, indent=2))
