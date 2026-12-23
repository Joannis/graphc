"""End-to-end batch names, review pins and typed resolution through both transports."""

import copy
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from uuid import UUID

cli, mcp, examples = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client, function


def changes(name):
    return json.loads((examples / name).read_text())["changes"]


named = changes("references.json")
direct = changes("release.json")
fixed = {a["args"]["id"][1:]: b["args"]["id"] for a, b in zip(named, direct, strict=True)}
options = ["-O2", "--policy", "release"]


def run(cmd, db, request=None, *, fail=False):
    p = subprocess.run(
        [cli, cmd, db, *options],
        input=json.dumps(request) if request else "",
        capture_output=True,
        text=True,
        timeout=90,
        check=False,
    )
    assert p.returncode == int(fail), (cmd, p.stdout[:1200], p.stderr[:1200])
    return json.loads(p.stderr if fail else p.stdout)


def command_line(root):
    db = root / "example.sqlite"

    # Assumptions are references to contract nodes, not predicate expressions.
    cases = [(["arg", 0], 0, "identity"), ([fixed["increment_rule"], 0], 1, "type")]
    for items, index, code in cases:
        malformed = copy.deepcopy(direct)
        obligation = malformed[-1]["args"]
        obligation["payload"]["contract"]["assumptions"] = items
        rejected = run("preview", db, {"changes": malformed}, fail=True)
        assert rejected["error"] == code and rejected["node"] == obligation["id"], rejected
        assert rejected["location"] == {"field": "contract.assumptions",
                                         "path": f"/{index}", "operation": "reference"}, rejected
        assert "must reference a contract UUID" in rejected["message"], rejected
    first = run("preview", db, {"changes": named})
    refs = first["refs"]
    assert set(refs) == fixed.keys() and "generated" not in first
    assert len({UUID(s) for s in refs.values()}) == len(named)
    assert run("preview", db, {"changes": named})["refs"] != refs
    request = {"changes": named, "if_review": first["review"]}
    assert run("apply", db, request, fail=True)["error"] == "review"
    request["refs"] = refs
    page = run("preview", db, {**request, "limit": 1, "offset": 1})
    assert page["review"] == first["review"] and page["refs"] == refs
    assert page["total"] == len(named)
    committed = run("apply", db, request)
    assert committed["refs"] == refs and committed["snapshot"] == first["snapshot"]
    assert committed["stats"]["test_executions"] == 2
    assert run("verify", db)["stats"]["query_executions"] == 0

    # Choosing the same logical IDs reproduces a separately authored snapshot.
    old = run("apply", root / "direct.sqlite", {"changes": direct})
    resolved = run("apply", root / "fixed.sqlite", {"changes": named[::-1], "refs": fixed})
    assert resolved["snapshot"] == old["snapshot"]
    assert resolved["changes"][::-1] == old["changes"]
    assert "refs" not in old
    brief = run(
        "apply", root / "summary.sqlite", {"changes": named, "refs": fixed, "summary_only": True}
    )
    assert brief["snapshot"] == old["snapshot"] and brief["refs"] == fixed
    assert brief["change_count"] == len(named) and "changes" not in brief
    return db, refs


def change(op, **args):
    return {"op": "graph." + op, "args": args}


def mutations(db, refs):
    with Client(mcp, db, *options, "--structured-only") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        law = call("query", id=refs["twice_rule"])["payload"]
        assert law["subject"] == refs["twice"]
        assert law["contract"]["assumptions"] == [refs["increment_rule"]]
        rev = call("query", id=refs["twice"])["revision"]
        patch = change(
            "mutate",
            id="$twice",
            if_revision=rev,
            edits=[{"path": "/2", "body": ["call", "$inc", ["arg", 0]]}],
        )
        proof = change("create", id="$proof", kind="proof", payload={"contract": "$twice_rule"})
        # The previous batch didn't create global aliases. Even display names
        # and protected references must be bound explicitly in this request.
        failed = call("batch", tx=tx, changes=[patch], error=True)
        assert failed["error"] == "reference"
        invalid = copy.deepcopy(patch)
        invalid["args"]["edits"][0]["body"][1] = "$unknown"
        failed = call("batch", tx=tx, changes=[proof, invalid], refs=refs, error=True)
        assert failed["error"] == "reference" and failed["node"] == refs["twice"]
        assert call("search", kind="proof", tx=tx)["total"] == 0
        delete = change("remove", id="$unit")
        assert call("batch", tx=tx, changes=[delete], refs=refs, error=True)["error"] == "protected"
        proposed = call("preview", tx=tx, changes=[patch, proof], refs=refs)
        staged = call(
            "batch",
            tx=tx,
            changes=[patch, proof],
            refs=proposed["refs"],
            if_review=proposed["review"],
        )
        assert staged["refs"] == proposed["refs"]
        proof_id = staged["refs"]["proof"]
        assert call("query", id=proof_id, tx=tx)["payload"] == {"contract": refs["twice_rule"]}
        assert call("verify", id=proof_id, tx=tx)["ok"]
        assert call("execute", id=refs["twice"], args=[40], tx=tx)["result"] == 42
        assert call("commit", tx=tx)["stats"]["test_executions"] == 0


def exports(db, refs):
    with Client(mcp, db, *options, "--allow-spec-changes") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        law_id = refs["twice_rule"]
        revision = call("query", id=law_id)["revision"]
        descriptor = {
            "target": "$twice",
            "interface": {"params": ["i64"], "result": "i64"},
            "effects": [],
            "contracts": {"$twice_rule": revision, law_id: revision},
        }
        payload = {
            "format": "graphc.exports/1",
            "interface": {"entry": "run", "exports": {"run": descriptor}},
        }
        item = change("create", id="$public", kind="module", payload=payload)
        assert call("batch", tx=tx, changes=[item], refs=refs, error=True)["error"] == "reference"
        del descriptor["contracts"][law_id]
        public = call("batch", tx=tx, changes=[item], refs=refs)["refs"]["public"]
        result = call("query", tx=tx, id=public)["payload"]["interface"]["exports"]["run"]
        assert result["contracts"] == {law_id: revision}
        assert result["target"] == refs["twice"]
        assert call("execute", tx=tx, entry="run", args=[40])["result"] == 42
        call("commit", tx=tx)


def brief_batch(db):
    with Client(mcp, db) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        group = call("describe", topic="batch")["changes"]
        del group[1]["args"]["id"]
        brief = call("batch", tx=tx, changes=group, summary_only=True)
        assert brief["change_count"] == 2 and "changes" not in brief
        (allocation,) = brief["generated"]
        assert allocation["index"] == 1
        test = call("query", tx=tx, id=allocation["id"])
        assert test["payload"]["subject"] == brief["refs"]["inc"]
        call("abort", tx=tx)
        preview = call("preview", changes=group)
        tx = call("begin")["tx"]
        staged = call("stage_review", tx=tx, review=preview["review"])
        assert staged["staged"] and staged["snapshot"] == preview["snapshot"]
        assert not {"refs", "changes", "generated"} & staged.keys()
        assert call("commit", tx=tx)["ok"]
    with Client(mcp, db) as agent:
        tx = agent.call("begin")["tx"]
        expired = agent.call("stage_review", tx=tx, review=preview["review"], error=True)
        assert expired["error"] == "review"


def data_positions(db):
    with Client(mcp, db, "--structured-only") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        key = agent.upload(b"$echo")
        sample = call("fixture", tx=tx, input_digest=key)["id"]
        fixture = {"fixture": "$sample", "digest": key}
        payload = {
            "interface": {"params": [], "result": "i64"},
            "effects": ["input", "output"],
            "body": ["fold", 5, ["input_length"], 0, ["emit", ["byte", ["local", 1]]]],
        }
        alias = change(
            "create", id="$echo", kind="function", payload=payload, metadata={"name": "$echo"}
        )
        raw = change(
            "add_test",
            subject="$echo",
            args=[],
            expected=111,
            input="$echo",
            expected_output="$echo",
        )
        pin = change(
            "add_test",
            id="$pinned",
            subject="$echo",
            args=[],
            expected=111,
            input=fixture,
            expected_output=fixture,
        )
        constant = change(
            "create",
            kind="constant",
            id="$answer",
            payload={"format": "graphc.constant/1", "resources": {"type": "i64", "value": 42}},
        )
        body = ["field", ["record", {"answer": ["const", "$answer"]}], "answer"]
        reader = change("create", kind="function", id="$reader", payload=function(body))
        opaque = change(
            "create",
            kind="module",
            id="$opaque",
            payload={"id": "$echo", "body": ["call", "$echo"], "target": "$echo"},
            dependencies=[{"kind": "implementation", "target": "$reader"}],
        )
        group = [raw, pin, alias, reader, constant, opaque]
        preview = call("preview", tx=tx, changes=group, refs={"sample": sample})
        (allocation,) = preview["generated"]
        assert allocation["index"] == 0
        ids = preview["refs"]
        assert len(ids) == len(group) and ids["sample"] == sample
        request = {"changes": group, "refs": ids, "if_review": preview["review"]}
        assert call("batch", tx=tx, error=True, **request)["error"] == "review"
        raw["args"]["id"] = allocation["id"]
        assert call("batch", tx=tx, **request)["snapshot"] == preview["snapshot"]
        node = call("query", tx=tx, id=ids["opaque"], fields=["payload", "dependencies"])
        assert node["payload"] == opaque["args"]["payload"]
        assert node["dependencies"] == [{"kind": "implementation", "target": ids["reader"]}]
        assert (
            call("query", tx=tx, id=ids["echo"], fields=["metadata"])["metadata"]["name"] == "$echo"
        )
        test = call("query", tx=tx, id=ids["pinned"])["payload"]
        assert test["input"] == test["expected_output"] == {"fixture": sample, "digest": key}
        assert call("execute", tx=tx, id=ids["reader"], args=[-123])["result"] == 42
        assert call("commit", tx=tx)["stats"]["test_executions"] == 2


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db, ids = command_line(root)
    mutations(db, ids)
    exports(db, ids)
    brief_batch(root / "summary-tests.sqlite")
    data_positions(root / "data.sqlite")
