"""Inspect precisely the part being edited. Malformed or stale replacements are atomic."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client, function, contract, ARG, RESULT

first, fn, check = [f"54000000-0000-4000-8000-{i:012d}" for i in [1, 2, 3]]
record = {"record": {"flag": "bool", "x": "i64"}}
state = ["local", 0]
expr = ["let", ["record", {"flag": True, "x": ["call", first, ARG]}],
        ["fold", 3, 3, ["field", ["local", 0], "x"],
         ["if", ["field", ["local", 2], "flag"], ["add", state, 1], state]]]
call_path, increment = "/1/1/x", "/2/4/2/2"


def command(verb, *args, data):
    raw = subprocess.check_output([cli, verb, db, *args], input=json.dumps(data), text=True)
    return json.loads(raw)


def patch(path, body):
    return {"path": path, "body": body}


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "edits.sqlite"
    with Client(server, db, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("create", tx=tx, id=first, kind="function", payload=function(["add", ARG, 2]))
        original = call("create", tx=tx, id=fn, kind="function", payload=function(expr))
        call("add_test", tx=tx, id=check, subject=fn, args=[4], expected=9)
        head = call("commit", tx=tx)["committed"]
        rev = original["revision"]
        info = call("describe", topic="expressions")
        assert info["example_body"] == ["add", ARG, 1] and info["edits"] == [patch("/2", 2)]
        calls = call("expressions", id=fn, target=first)
        assert calls["total"] == 1 and "body" not in calls
        call_id = calls["items"][0]["expression_id"]
        assert calls["items"] == [{"path": call_path, "operation": "call", "target": first,
                                   "type": "i64", "expression_id": call_id}]
        assert call("expressions", id=fn, expression_id=call_id, depth=0) == calls
        assert call("expressions", id=fn, operation="call") == calls
        assert call("expressions", id=fn, operation="call", depth=1)["total"] == 0
        assert call("expressions", id=fn, operation="call", depth=2)["total"] == 1
        assert call("expressions", id=fn, path="/1", depth=1)["total"] == 3
        assert call("expressions", id=fn, path="/2/3", verbose=True)["scope"]["locals"] == [record]
        selected = call("expressions", id=fn, path="/2/4/2", depth=1, verbose=True)
        assert selected["scope"] == {"params": ["i64"], "locals": ["i64", "i64", record], "effects": []}
        assert selected["type"] == "i64" and selected["body"] == ["add", state, 1]
        assert selected["stats"]["query_executions"] == 0 and selected["revision"] == rev
        increment_id = selected["items"][-1]["expression_id"]
        assert selected["items"][-1] == {"operation": "integer", "path": increment,
                                         "type": "i64", "value": 1, "expression_id": increment_id}
        all_rows = call("expressions", id=fn, limit=100)["items"]
        paged = []
        while True:
            result = call("expressions", id=fn, limit=3, offset=len(paged))
            paged.extend(result["items"])
            if "next" not in result:
                break
        assert paged == all_rows
        assert len({row["expression_id"] for row in paged}) == len(paged)
        for site, row in enumerate(paged, 1):
            value = expr
            for key in row["path"].split("/")[1:]:
                value = value[int(key)] if isinstance(value, list) else value[key]
            selected = call("expressions", id=fn, path=row["path"], depth=0, verbose=True)
            assert selected["body"] == value and selected["total"] == 1
            by_site = call("expressions", id=fn, site=site, depth=0, verbose=True)
            assert by_site["body"] == value and by_site["items"] == [row]
            by_id = call("expressions", id=fn, expression_id=row["expression_id"], depth=0)
            assert by_id["items"] == [row]
        for invalid in [-1, 0, len(paged) + 1, 4097]:
            assert call("expressions", id=fn, site=invalid, error=True)["error"] == "path"
        assert call("expressions", id=fn, site=1, path="", error=True)["error"] == "field"
        for depth in (-1, 49):
            assert call("expressions", id=fn, depth=depth, error=True)["error"] == "range"
        assert call("expressions", id=check, error=True)["error"] == "type"
        assert call("expressions", id=fn, target=first, operation="let", error=True)["error"] == "field"

        tx = call("begin")["tx"]

        def reject(edits, **extra):
            return call("mutate", id=fn, tx=tx, if_revision=rev, error=True, edits=edits, **extra)

        for path in ("1", "/0", "/1/1", call_path + "/1", "/2/1", "/2/3/2", "/02", "/2/", "/-1"):
            assert call("expressions", id=fn, path=path, error=True)["error"] == "path"
            assert reject([patch(increment, 2), patch(path, 3)])["error"] == "path"
        for edits in ([patch("", 9), patch("/1", 0)], [patch("/2", 7), patch("/2/2", 5)],
                      [patch(increment, 1), patch(increment, 1)]):
            assert reject(edits)["error"] == "path"
        for key in ("slash/tag", "", "a~1b"):
            malformed = reject([patch("/1", ["record", {key: 42}])])
            assert malformed["error"] == "type" and malformed["location"]["path"] == "/1"
        assert reject([])["error"] == "limit"
        assert reject([patch("", 9)] * 257)["error"] == "limit"
        assert reject([patch("", 9)], body=9)["error"] == "field"
        assert call("mutate", id=fn, tx=tx, edits=[patch("", 9)], error=True)["error"] == "field"
        error = reject([patch(increment, True)])
        assert error["error"] == "type" and error["node"] == fn
        assert error["location"] == {"field": "body", "path": "/2/4/2", "operation": "add"}
        bad_call = reject([patch(call_path, ["call", "invalid", ARG])])
        assert bad_call["location"]["path"] == call_path and bad_call["node"] == fn
        assert reject([patch(increment, ["local", 3])])["location"]["path"] == increment
        bad_claim = call("create", tx=tx, kind="contract", payload=contract(
            fn, ["eq", RESULT, ["local", 0]]), error=True)
        assert bad_claim["location"] == {"field": "contract.ensures", "path": "/2", "operation": "local"}
        bad_property = call("add_test", tx=tx, subject=fn, suite="property", seed=1, cases=1,
                            predicate=["and", True, ["gt", False, 0]], error=True)
        assert bad_property["location"]["field"] == "predicate"
        assert bad_property["location"]["path"] == "/2"
        assert call("diff", tx=tx)["total"] == 0
        edits = [patch(increment, 0), patch(call_path, ["add", ARG, 5])]
        accepted = call("mutate", tx=tx, id=fn, if_revision=rev, edits=edits)
        assert accepted["revision"] != rev
        assert reject(edits)["error"] == "conflict"
        assert call("dependencies", id=fn, tx=tx)["total"] == 0
        assert call("dependencies", id=fn)["total"] == 1
        assert call("execute", tx=tx, id=fn, args=[4])["result"] == 9
        assert call("commit", tx=tx)["stats"]["test_executions"] == 1
        assert call("expressions", id=fn, snapshot=head, target=first) == calls

        tx = call("begin")["tx"]
        literal = ["literal", {"array": {"enum": ["call", "assert"]}, "length": 2}, ["call", "assert"]]
        payload = {"interface": {"params": [], "result": literal[1]}, "effects": [], "body": literal}
        node = call("create", tx=tx, kind="function", payload=payload)
        assert call("expressions", tx=tx, id=node["id"])["total"] == 1
        bad = call("mutate", tx=tx, id=node["id"], if_revision=node["revision"],
                   edits=[patch("/2/1", 0)], error=True)
        assert bad["error"] == "path"
        guard = call("create", tx=tx, kind="function", payload=function(["assert", True, ARG]))
        error = call("mutate", tx=tx, id=guard["id"], if_revision=guard["revision"],
                     edits=[patch("/1", False)], error=True)
        assert error["error"] == "protected"
        call("abort", tx=tx)

    location = command("call", "graph.expressions", data={"id": fn, "path": call_path, "depth": 0})
    assert location["items"][0]["operation"] == "add"
    result = command("apply", data={"changes": [{"op": "graph.mutate", "args": {
        "id": fn, "if_revision": location["revision"],
        "edits": [patch(call_path, ["call", first, ARG]), patch(increment, 1)]}}]})
    assert result["changes"][0]["revision"] == rev and result["stats"]["query_executions"] == 0
