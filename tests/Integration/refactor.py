"""CLI reviews, signature migration, authorization, atomic failures and native evaluation."""

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import ARG, RESULT, Client, function

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
tools = parser.parse_args().bin
server = tools / "graph-mcp"
seed = json.loads((examples / "release.json").read_text())
inc, twice, unit, integration, law, caller_law = (row["args"]["id"] for row in seed["changes"])
spec = "--allow-spec-changes"
critical = ["--policy", "critical"]
one = ["add", ARG, 1]
equivalent = {
    "action": "replace",
    "pattern": ["add", {"bind": "x"}, 1],
    "replacement": ["sub", {"use": "x"}, -1],
    "expect": 1,
}


def command(db, verb, data, *args, code=0):
    proc = subprocess.run(
        [tools / "graphc", verb, db, *args],
        input=json.dumps(data),
        text=True,
        capture_output=True,
        timeout=90,
        check=False,
    )
    assert proc.returncode == code, (verb, data, proc.stdout[:1500], proc.stderr[:1500])
    return json.loads(proc.stderr if code == 1 else proc.stdout)


def cli(db):
    initial = command(db, "apply", seed, *critical)
    base = initial["committed"]
    site = command(db, "call", {"pattern": one}, "graph.find")["items"][0]
    calls = command(db, "call", {"target": inc}, "graph.find")
    assert calls["functions_scanned"] == 1 and calls["total"] == 2
    assert [row["path"] for row in calls["items"]] == ["", "/2"]
    influence = command(db, "call", {"mode": "impact", "id": inc}, "graph.find")
    assert influence["counts"] == {"function": 2, "contract": 2, "test": 2}
    request = {"steps": [equivalent], "if_base": base}
    plan = command(db, "preview", request, *critical)
    assert plan["verified"] and not plan["staged"] and "committed" not in plan
    assert plan["before"] == initial["snapshot"] != plan["snapshot"]
    assert plan["affected"]["counts"] == influence["counts"]
    assert plan["impact"]["compile_candidates"] == plan["affected"]["compile_candidates"] == 1
    assert plan["impact"]["evidence_invalidated"] == {"test": 2, "proof": 0, "contract": 2}
    assert [row["id"] for row in plan["affected"]["items"] if row.get("compile_candidate")] == [inc]
    assert plan["verification"]["stats"]["test_executions"] == 2
    approved = {**request, "if_review": plan["review"]}
    warm = command(db, "preview", {**approved, "limit": 1}, *critical)
    assert warm["verification"]["stats"]["test_executions"] == 0
    assert warm["affected"]["next"] == 1 and warm["affected"]["total"] == 6
    fresh = command(db, "preview", {**approved, "offset": 1}, *critical, "--no-cache")
    assert fresh["affected"]["items"] == plan["affected"]["items"][1:]
    assert fresh["verification"]["stats"]["test_executions"] == 2
    assert not fresh["impact"]["cache_checked"]
    for change in (
        {"verify": False},
        {"if_review": "f" * 64},
        {"steps": [dict(equivalent, id=inc)]},
    ):
        rejected = command(db, "apply", {**approved, **change}, *critical, code=1)
        assert rejected["error"] == "conflict", rejected
    unsafe = {"steps": [{"action": "replace", "id": inc, "pattern": 1, "replacement": 2}]}
    failed = command(db, "apply", unsafe, *critical, code=2)
    assert not failed["ok"] and not failed["staged"] and "review" not in failed
    assert not failed["verification"]["ok"] and failed["verification"]["results"]
    assert command(db, "call", {"pattern": one}, "graph.find")["commit"] == base
    commit = command(db, "apply", approved, *critical)
    assert commit["refactor"]["staged"] and commit["snapshot"] == plan["snapshot"]
    assert commit["stats"]["test_executions"] == 0
    assert command(db, "apply", approved, *critical, code=1)["error"] == "conflict"
    assert command(db, "call", {"pattern": one, "snapshot": base}, "graph.find")["items"][0] == site
    moved = command(db, "call", {"expression_id": site["expression_id"], "id": inc}, "graph.find")
    assert moved["items"][0]["operation"] == "sub"
    assert command(db, "call", {"id": twice, "args": [40]}, "graph.execute")["result"] == 42


def query(call, node, key="body", **view):
    return call("query", id=node, fields=[key], **view)[key]


def signature(db):
    command(db, "apply", seed, *critical)
    with Client(server, db, spec, *critical) as session:
        call = session.call
        tx = call("begin")["tx"]
        prop = call(
            "add_test",
            suite="property",
            tx=tx,
            subject=inc,
            seed=10,
            cases=4,
            predicate=["eq", RESULT, one],
        )["id"]
        pin = call("query", id=law)["revision"]
        binding = dict(
            target=inc,
            interface={"params": ["i64"], "result": "i64"},
            effects=[],
            contracts={law: pin},
        )
        exported = {
            "format": "graphc.exports/1",
            "interface": {"entry": "increment", "exports": {"increment": binding}},
        }
        module = call("create", tx=tx, kind="module", payload=exported)["id"]
        base = call("commit", tx=tx)["committed"]
        before = call("exports")["public_interface"]
        old_calls = call("find", target=inc)["items"]
        args = [{"type": "bool", "default": True}, 0]
        step = dict(action="signature", id=inc, params=args)
        tx = call("begin")["tx"]
        plan = call("refactor", tx=tx, steps=[step])
        assert plan["verified"] and plan["affected"]["exports"] == 1
        assert plan["steps"][0]["calls"] == 2 and plan["steps"][0]["obligations"] == 3
        assert plan["change_count"] == 6
        with Client(server, db) as unprivileged:
            rejected = unprivileged.call(
                "refactor", steps=[step], if_review=plan["review"], error=True
            )
            assert rejected["error"] == "protected"
        policy = db.with_suffix(".json")
        policy.write_text(
            json.dumps({"format": "graphc.policy/1", "require": [], "pins": {law: pin}})
        )
        with Client(server, db, spec, "--policy-file", policy) as pinned:
            denied = pinned.call("refactor", steps=[step], if_review=plan["review"], error=True)
            assert not denied["staged"] and denied["verification"]["diagnostics"]
            assert pinned.call("query", id=law)["revision"] == pin
        staged = call("stage_review", tx=tx, review=plan["review"])
        assert staged["staged"] and staged["verified"]
        assert call("exports")["public_interface"] == before
        assert call("exports", tx=tx)["public_interface"] != before
        after_law = call("query", id=law, tx=tx, fields=["payload"])
        condition = ["eq", RESULT, ["add", ["arg", 1], 1]]
        assert after_law["payload"]["contract"]["ensures"] == condition
        assert query(call, prop, "payload", tx=tx)["predicate"] == condition
        assert query(call, unit, "payload", tx=tx)["args"] == [True, 41]
        exported = query(call, module, "payload", tx=tx)["interface"]["exports"]["increment"]
        assert (
            exported["contracts"] == {law: after_law["revision"]} and after_law["revision"] != pin
        )
        assert exported["interface"]["params"] == ["bool", "i64"]
        assert call("find", tx=tx, mode="unused_parameters")["items"][0]["index"] == 0
        calls = call("find", target=inc, tx=tx)["items"]
        assert [x["expression_id"] for x in calls] == [x["expression_id"] for x in old_calls]
        assert [x["path"] for x in calls] == ["", "/3"]
        call("commit", tx=tx)
        assert call("execute", entry="increment", args=[False, 41])["result"] == 42
        assert call("execute", entry="increment", snapshot=base, args=[41])["result"] == 42
        assert call("execute", id=twice, args=[40])["result"] == 42
        # A supplied body cannot silently discard references from a predicate.
        reject = call("refactor", steps=[dict(step, params=[0], body=42)], error=True)
        assert reject["error"] == "signature"
        tx = call("begin")["tx"]
        call("refactor", tx=tx, preview=False, steps=[dict(step, params=[1])])
        call("commit", tx=tx)
        assert call("exports")["public_interface"] == before
        assert query(call, twice) == ["call", inc, ["call", inc, ARG]]
        assert call("verify")["stats"]["test_executions"] == 0
    assert command(db, "verify", {}, "--no-cache", *critical)["ok"]


def atomicity(db):
    command(db, "apply", seed)
    with Client(server, db, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        second = call("begin")["tx"]
        old = call("diff", tx=tx)
        preview = call("refactor", steps=[equivalent], tx=tx)
        review = preview["review"]
        assert call("stage_review", tx=second, review=review, error=True)["error"] == "review"
        call("mutate", id=inc, name="renamed", tx=tx)
        assert call("stage_review", tx=tx, review=review, error=True)["error"] == "conflict"
        assert query(call, inc, tx=tx) == one
        assert call("diff", tx=second) == old
        version = call("query", tx=tx, id=inc)["revision"]
        for invalid, code in [
            (dict(equivalent, expect=2), "conflict"),
            (dict(equivalent, id=inc, if_revision="1" * 64), "conflict"),
            (dict(equivalent, replacement={"use": "missing"}), "pattern"),
            (dict(equivalent, bogus=True), "field"),
            ({"action": "replace", "replacement": 4}, "field"),
            ({"action": "inline", "target": inc, "id": twice, "expression_id": unit}, "path"),
            ({"action": "signature", "id": inc, "params": [0, 0]}, "signature"),
            ({"action": "signature", "id": inc, "params": []}, "signature"),
            ({"action": "prune", "ids": [inc]}, "referenced"),
            ({"action": "unknown"}, "operation"),
        ]:
            error = call("refactor", steps=[invalid], tx=tx, preview=False, error=True)
            assert error["error"] == code, (invalid, error)
        for tail in [
            {"action": "replace", "id": inc, "pattern": -1, "replacement": True},
            {"action": "replace", "id": inc, "pattern": 300, "replacement": 42},
        ]:
            error = call("refactor", steps=[equivalent, tail], tx=tx, preview=False, error=True)
            assert error["error"] in ("type", "no_match")
            assert query(call, inc, tx=tx) == one
        assert call("query", tx=tx, id=inc)["revision"] == version
        assert (
            call("refactor", preview=False, steps=[equivalent], error=True)["error"]
            == "transaction"
        )
        # A caller with a contract still needs a proof for a new direct callee.
        extract = {"action": "extract", "id": inc, "name": "helper", "pattern": one}
        failure = call("refactor", steps=[extract], tx=tx, preview=False, error=True)
        assert not failure["staged"] and not failure["verified"] and "review" not in failure
        assert call("find", operation="call", id=inc, tx=tx)["total"] == 0
        pending = call("refactor", steps=[extract], tx=tx, preview=False, verify=False)
        assert pending["staged"] and not pending["verified"] and "verification" not in pending
        assert not call("commit", tx=tx, error=True)["ok"]
        call("abort", tx=tx)
        assert query(call, inc) == one
        call("abort", tx=second)


def guards(db):
    with Client(server, db) as session:
        call = session.call
        tx = call("begin")["tx"]
        pred = function(["ge", ARG, 0])
        pred["interface"]["result"] = "bool"
        check = call("create", tx=tx, kind="function", payload=pred)["id"]
        guarded = function(["assert", ["call", check, ARG], ARG])
        subject = call("create", tx=tx, kind="function", payload=guarded)["id"]
        call("commit", tx=tx)
        tx = call("begin")["tx"]
        for edit in [
            {"action": "replace", "id": check, "pattern": 0, "replacement": -1},
            {"action": "replace", "id": subject, "operation": "assert", "replacement": ARG},
            {"action": "inline", "target": check},
            {"action": "extract", "name": "guarded", "id": subject, "operation": "assert"},
            {"action": "prune", "ids": [subject]},
        ]:
            result = call("refactor", steps=[edit], tx=tx, preview=False, verify=False, error=True)
            assert result["error"] == "protected", result
            assert call("diff", tx=tx)["total"] == 0
        call("abort", tx=tx)


def recursive_and_inductive(db):
    with Client(server, db, spec) as session:
        call = session.call
        tx = call("begin")["tx"]
        second = ["arg", 1]
        branch = ["call", inc, ["sub", ARG, 1], ["add", second, 1]]
        loop = function(["if", ["le", ARG, 0], second, branch])
        loop["interface"]["params"].append("i64")
        call("create", tx=tx, id=inc, kind="function", payload=loop)
        call("add_test", tx=tx, subject=inc, args=[3, 9], expected=12)
        acc, index = ["local", 0], ["local", 1]
        count = function(["fold", 1024, ARG, 0, ["add", acc, 1]])
        node = call("create", tx=tx, kind="function", payload=count)["id"]
        law = {
            "subject": node,
            "contract": {
                "requires": ["and", ["ge", ARG, 0], ["le", ARG, 1024]],
                "ensures": ["eq", RESULT, ARG],
                "assumptions": [],
            },
            "invariant": ["and", ["eq", acc, index], ["le", index, ARG]],
        }
        claim = call("create", tx=tx, kind="contract", payload=law)["id"]
        call("commit", tx=tx)
        tx = call("begin")["tx"]
        steps = [
            {"action": "signature", "id": inc, "params": [1, 0]},
            {"action": "signature", "id": node, "params": [{"type": "bool", "default": False}, 0]},
        ]
        applied = call("refactor", tx=tx, preview=False, steps=steps)
        assert applied["staged"] and applied["steps"][0]["calls"] == 1
        updated = query(call, claim, "payload", tx=tx)
        assert updated["invariant"] == ["and", ["eq", acc, index], ["le", index, second]]
        assert updated["contract"]["requires"] == ["and", ["ge", second, 0], ["le", second, 1024]]
        call("commit", tx=tx)
        assert call("execute", id=inc, args=[9, 3])["result"] == 12
        assert call("execute", id=node, args=[True, 101])["result"] == 101
        assert call("verify")["stats"]["solver_checks"] == 0
    assert command(db, "verify", {}, "--no-cache")["ok"]


with tempfile.TemporaryDirectory() as work:
    for case in (cli, signature, atomicity, guards, recursive_and_inductive):
        case(Path(work) / (case.__name__ + ".sqlite"))
