"""Prove graph rewrites over CLI and MCP, including failure and review boundaries."""

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import ARG, RESULT, Client, contract, function

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
tools = parser.parse_args().bin
server = tools / "graph-mcp"
seed = json.loads((examples / "release.json").read_text())
inc, twice, unit, integration, law, caller_law = (row["args"]["id"] for row in seed["changes"])
spec = "--allow-spec-changes"
good = {
    "action": "replace",
    "id": inc,
    "pattern": ["add", {"bind": "x"}, 1],
    "replacement": ["sub", {"use": "x"}, -1],
}
bad = {"action": "replace", "id": inc, "pattern": 1, "replacement": 2}


def command(db, verb, request, *args, code=0):
    proc = subprocess.run(
        [tools / "graphc", verb, db, *args],
        input=json.dumps(request),
        text=True,
        capture_output=True,
        timeout=90,
        check=False,
    )
    assert proc.returncode == code, (verb, request, proc.stdout[:1500], proc.stderr[:1500])
    return json.loads(proc.stderr if code == 1 else proc.stdout)


def no_execution(stats):
    for key in (
        "test_cases",
        "test_executions",
        "compilation_executions",
        "external_calls",
        "external_replayed",
        "jit_links",
    ):
        assert stats[key] == 0, stats


def cli(db):
    initial = command(db, "apply", seed)
    base = initial["committed"]
    method = "graph.equivalence"
    request = {"id": inc, "target": twice, "verbose": True}
    difference = command(db, "call", request, method, code=2)
    assert difference["status"] == "disproven"
    example = difference["details"]["counterexample"]
    assert example["args"] == [0] and example["canonical"] and not example["abstract"]
    for key, node in (("left", inc), ("right", twice)):
        run = command(db, "call", {"id": node, "args": example["args"]}, "graph.execute")
        assert example[key]["result"] == run["result"]
    no_execution(difference["stats"])
    for warm, flags in ((True, []), (False, ["--no-cache"])):
        same = command(db, "call", request, method, *flags, code=2)
        assert same["key"] == difference["key"] and same["details"] == difference["details"]
        assert (same["stats"]["solver_checks"] == 0) == warm
        query = same["stats"]["queries"]["equivalence"]
        assert query["executed"] == int(not warm) and query["reused"] == int(warm)

    plan = {"steps": [good], "equivalence": True}
    preview = command(db, "preview", {**plan, "limit": 1})
    check = preview["equivalence"]
    assert check["status"] == "proven" and check["checked"] == check["total"] == 2
    assert [row["id"] for row in check["items"]] == [inc]
    assert check["next"] == 1 and preview["verified"]
    assert check["stats"]["solver_checks"] == 1
    no_execution(check["stats"])
    approved = {**plan, "if_review": preview["review"]}
    warm = command(db, "preview", {**approved, "offset": 1})["equivalence"]
    assert warm["stats"]["solver_checks"] == 0 and warm["items"][0]["id"] == twice
    assert warm["items"][0]["details"]["left_depth"] == 2
    assert warm["items"][0]["details"]["mode"] == "congruence"
    assert warm["items"][0]["details"]["premises"] == [inc]
    for gate in (None, False, {"roots": [inc]}, {"roots": [twice], "left_contracts": [law]}):
        changed = dict(approved)
        del changed["equivalence"]
        if gate is not None:
            changed["equivalence"] = gate
        assert command(db, "apply", changed, code=1)["error"] == "conflict"
    unsafe = command(db, "apply", {**plan, "steps": [bad], "offset": 100}, code=2)
    assert not unsafe["staged"] and "review" not in unsafe and "committed" not in unsafe
    assert not unsafe["verified"] and "verification" not in unsafe
    assert unsafe["equivalence"]["failure"]["status"] == "disproven"
    assert command(db, "call", {}, "graph.history")["head"] == base
    commit = command(db, "apply", approved)
    assert commit["refactor"]["equivalence"]["stats"]["solver_checks"] == 0
    assert commit["snapshot"] == preview["snapshot"]
    proof = command(db, "call", {"id": twice, "from": base}, method)
    assert proof["before"] == initial["snapshot"] and proof["snapshot"] == commit["snapshot"]
    assert proof["key"] == warm["items"][0]["key"] and proof["status"] == "proven"
    scoped = command(
        db,
        "call",
        {"id": twice, "from": base, "left_contracts": [law], "right_contracts": [caller_law]},
        method,
    )
    assert scoped["details"]["mode"] == "contracts" and scoped["key"] != proof["key"]
    assert command(db, "call", {"id": inc, "snapshot": base}, method, code=1)["error"] == "field"


def atomic(db):
    command(db, "apply", seed)
    with Client(server, db, spec, "--structured-only") as client:
        call = client.call
        assert "equivalence" in call("describe")["topics"]
        assert "contracts" in call("describe", topic="equivalence")
        tx = call("begin")["tx"]
        call("mutate", id=inc, name="my local edit", tx=tx)
        before = call("diff", tx=tx)
        preview = call("refactor", steps=[good], tx=tx, equivalence=True, verify=False)
        assert preview["ok"] and not preview["verified"]
        blocked = call(
            "refactor",
            steps=[bad],
            tx=tx,
            preview=False,
            verify=False,
            equivalence=True,
            summary_only=True,
            error=True,
        )
        assert not blocked["staged"] and not blocked["ok"] and "review" not in blocked
        assert blocked["equivalence"]["failure"]["details"]["counterexample"]["args"] == [0]
        assert call("diff", tx=tx) == before

        for gate in (
            {"roots": []},
            {},
            {"roots": [inc, inc]},
            {"roots": [unit]},
            {"roots": [inc], "requires": False},
            {"roots": [inc], "left_contracts": [law, law]},
            {"roots": [twice], "right_contracts": [unit]},
            "true",
            None,
        ):
            rejected = call(
                "refactor",
                steps=[good],
                tx=tx,
                preview=False,
                verify=False,
                equivalence=gate,
                error=True,
            )
            assert "error" in rejected
        assert call("diff", tx=tx) == before
        # A failed comparison must not replace the earlier successful review.
        staged = call("stage_review", tx=tx, review=preview["review"])
        assert staged["staged"] and staged["equivalence"]["stats"]["solver_checks"] == 0
        draft = call("equivalence", id=twice, tx=tx)
        assert draft["status"] == "proven" and draft["from"] == before["base"]
        call("mutate", id=inc, body=["if", ["eq", ARG, 99], 0, ["add", ARG, 1]], tx=tx)
        bad_draft = call("equivalence", id=inc, tx=tx, error=True)
        assert bad_draft["details"]["counterexample"]["args"] == [99]
        domain = ["ne", ARG, 99]
        limited = call("equivalence", id=inc, tx=tx, requires=domain)
        assert limited["requires"] == domain and limited["status"] == "proven"
        empty = call("equivalence", id=inc, tx=tx, requires=False, error=True)
        assert empty["status"] == "unsupported" and not empty["reusable"]
        assert call("equivalence", id=inc, tx=tx, requires=["result"], error=True)["error"]
        assert call("equivalence", id=inc, branch="main", tx=tx, error=True)["error"] == "view"
        call("abort", tx=tx)

        tx = call("begin")["tx"]
        step = {"action": "signature", "id": inc, "params": [{"type": "bool", "default": True}, 0]}
        invalid = call("refactor", steps=[step], equivalence=True, tx=tx, preview=False, error=True)
        assert not invalid["staged"] and invalid["equivalence"]["status"] == "unsupported"
        selected = call("refactor", steps=[step], equivalence={"roots": [twice]}, tx=tx)
        scoped = selected["equivalence"]
        assert scoped["scope"] == "selected" and scoped["checked"] == 1 and scoped["affected"] == 2
        assert scoped["items"][0]["id"] == twice
        assert call("stage_review", review=selected["review"], tx=tx)["staged"]
        assert call("equivalence", id=twice, tx=tx)["ok"]
        call("abort", tx=tx)

        # Equivalence of the new helper call cannot discharge the caller's
        # existing contract, which needs a premise for the new callee.
        extract = {"action": "extract", "id": inc, "operation": "add", "name": "helper"}
        tx = call("begin")["tx"]
        missing = call(
            "refactor", steps=[extract], equivalence=True, tx=tx, preview=False, error=True
        )
        assert missing["equivalence"]["ok"] and not missing["verification"]["ok"]
        assert "review" not in missing and call("diff", tx=tx)["total"] == 0
        draft = call(
            "refactor", steps=[extract], equivalence=True, tx=tx, preview=False, verify=False
        )
        assert draft["staged"] and draft["equivalence"]["ok"] and not draft["verified"]
        assert not call("commit", tx=tx, error=True)["ok"]
        call("abort", tx=tx)

    with Client(server, db, "--structured-only") as restricted:
        # A scoped proof of the caller never grants permission to migrate
        # the helper's tests and contract.
        denied = restricted.call(
            "refactor", steps=[step], equivalence={"roots": [twice]}, error=True
        )
        assert denied["error"] == "protected"


def transforms(db):
    with Client(server, db, spec) as client:
        call = client.call
        tx = call("begin")["tx"]
        product = ["mul", ARG, 2]
        root = call("create", tx=tx, kind="function", payload=function(product))["id"]
        caller = call("create", tx=tx, kind="function", payload=function(["call", root, ARG]))["id"]
        sensor = function(["external", "meter.read", 1])
        sensor["capabilities"] = {"meter.read": sensor["interface"]}
        external = call("create", tx=tx, kind="function", payload=sensor)["id"]
        call("commit", tx=tx)

        def prove(step):
            preview = call("refactor", steps=[step], equivalence=True)
            proof = preview["equivalence"]
            assert proof["checked"] == proof["affected"] == 2
            assert {item["id"] for item in proof["items"]} == {root, caller}
            tx = call("begin")["tx"]
            approved = call("stage_review", review=preview["review"], tx=tx)
            assert approved["staged"] and approved["equivalence"]["stats"]["solver_checks"] == 0
            call("commit", tx=tx)
            return preview["steps"][0]

        extracted = prove({"action": "extract", "id": root, "pattern": product, "name": "double"})
        helper = extracted["helper"]["id"]
        prove({"action": "inline", "target": helper})
        tx = call("begin")["tx"]
        for step, node, reason in [
            ({"action": "prune", "ids": [helper]}, helper, "function removed"),
            (dict(bad, id=external), external, "external calls have no formal model"),
        ]:
            result = call(
                "refactor", tx=tx, steps=[step], equivalence=True, preview=False, error=True
            )
            assert not result["staged"] and "review" not in result
            failed = result["equivalence"]["failure"]
            assert failed["status"] == "unsupported" and failed["id"] == node
            assert failed["details"]["reason"] == reason
            no_execution(result["equivalence"]["stats"])
            assert call("diff", tx=tx)["total"] == 0
        call("abort", tx=tx)


def loop_caller(db):
    with Client(server, db, spec) as client:
        call = client.call
        tx = call("begin")["tx"]
        loops = ["fold", 1024, ARG, 0, ["add", ["local", 0], 1]]
        helper = call("create", tx=tx, kind="function", payload=function(loops))["id"]
        body = ["add", ["call", helper, ARG], 1]
        root = call("create", tx=tx, kind="function", payload=function(body))["id"]
        call("commit", tx=tx)
        tx = call("begin")["tx"]
        proof = call("refactor", steps=[dict(good, id=root)], tx=tx, equivalence=True)
        item = proof["equivalence"]["items"][0]
        assert item["id"] == root and item["status"] == "proven"
        assert item["details"]["mode"] == "shared_calls" and item["details"]["callees"] == [helper]
        uncertain = call(
            "refactor",
            steps=[dict(bad, id=root)],
            tx=tx,
            preview=False,
            verify=False,
            equivalence=True,
            error=True,
        )
        failure = uncertain["equivalence"]["failure"]
        assert failure["status"] == "unknown" and "counterexample" not in failure["details"]
        assert not uncertain["staged"] and call("diff", tx=tx)["total"] == 0
        staged = call("stage_review", tx=tx, review=proof["review"])
        assert staged["staged"] and staged["equivalence"]["stats"]["solver_checks"] == 0
        call("commit", tx=tx)
        assert call("execute", id=root, args=[3])["result"] == 4
        assert call("execute", id=root, args=[1025], error=True)["error"] == "bounds"


def fanout(db):
    def node(n):
        return f"fa000000-0000-4000-8000-{n:012d}"

    with Client(server, db, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        helper = node(0)
        call("create", tx=tx, id=helper, kind="function", payload=function(["add", ARG, 1]))
        payload = function(["call", helper, ARG])
        changes = [
            {"op": "graph.create", "args": {"id": node(i), "kind": "function", "payload": payload}}
            for i in range(1, 257)
        ]
        call("batch", tx=tx, changes=changes[:-1], summary_only=True)
        call("commit", tx=tx)
        request = {
            "steps": [dict(good, id=helper)],
            "summary_only": True,
            "offset": 255,
            "limit": 1,
        }
        proof = call("refactor", equivalence=True, **request)["equivalence"]
        assert proof["checked"] == proof["affected"] == proof["total"] == 256
        assert len(proof["items"]) == 1 and proof["items"][0]["id"] == node(255)
        assert proof["stats"]["solver_checks"] == 1
        no_execution(proof["stats"])
        tx = call("begin")["tx"]
        call("create", tx=tx, **changes[-1]["args"])
        rejected = call("refactor", tx=tx, equivalence=True, preview=False, error=True, **request)
        assert rejected["error"] == "limit" and call("diff", tx=tx)["total"] == 1
        roots = {"roots": [node(i) for i in range(1, 257)]}
        scoped = call("refactor", tx=tx, equivalence=roots, **request)["equivalence"]
        assert scoped["checked"] == 256 and scoped["affected"] == 257
        assert scoped["items"][0]["id"] == node(256)
        assert scoped["stats"]["solver_checks"] == 0
        call("abort", tx=tx)


def compose(db):
    with Client(server, db, spec) as client:
        call = client.call
        tx = call("begin")["tx"]
        helper = call("create", tx=tx, kind="function", payload=function(ARG))["id"]
        root = call(
            "create", tx=tx, kind="function", payload=function(["add", ["call", helper, ARG], 1])
        )["id"]
        lhs = call("create", tx=tx, kind="contract", payload=contract(helper, ["le", RESULT, ARG]))[
            "id"
        ]
        rhs = call("create", tx=tx, kind="contract", payload=contract(helper, ["ge", RESULT, ARG]))[
            "id"
        ]
        rule = call(
            "create",
            tx=tx,
            kind="contract",
            payload=contract(root, ["eq", RESULT, ["add", ARG, 1]], [lhs, rhs]),
        )["id"]
        call("commit", tx=tx)
        assert sorted(call("smt", id=rule)["assumptions"]) == sorted([lhs, rhs])
        step = dict(good, id=root)
        complete = {"roots": [root], "left_contracts": [lhs, rhs], "right_contracts": [rule]}
        plan = call("refactor", steps=[step], equivalence=complete)
        assert plan["equivalence"]["items"][0]["details"]["mode"] == "contracts"
        weak = dict(complete, left_contracts=[lhs])
        skipped = call("refactor", steps=[step], equivalence=weak, error=True)
        assert skipped["equivalence"]["status"] == "unknown"
        assert not skipped["staged"] and "review" not in skipped
        draft = call("begin")["tx"]
        staged = call("stage_review", tx=draft, review=plan["review"])
        assert staged["staged"] and staged["equivalence"]["status"] == "proven"
        call("mutate", tx=draft, id=helper, body=["if", ["eq", ARG, 0], -1, ARG])
        failure = call("equivalence", id=root, tx=draft, right_contracts=[lhs, rhs], error=True)
        assert failure["status"] == "unsupported" and failure["details"]["node"] == rhs
        call("abort", tx=draft)

    with Client(server, db, "--tools", "graph.equivalence", "--solver-rlimit", "1") as limited:
        tools = limited.rpc("tools/list", {})["tools"]
        assert [item["name"] for item in tools] == ["graph.equivalence"]
        result = limited.call("equivalence", id=helper, target=root, error=True)
        assert result["status"] in ("unknown", "timeout") and not result["reusable"]
        no_execution(result["stats"])


with tempfile.TemporaryDirectory() as work:
    directory = Path(work)
    cli(directory / "cli.sqlite")
    atomic(directory / "mcp.sqlite")
    transforms(directory / "transforms.sqlite")
    loop_caller(directory / "loop.sqlite")
    fanout(directory / "fanout.sqlite")
    compose(directory / "compose.sqlite")
