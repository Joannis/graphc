"""Malformed signatures retain their precise parameter/result field and node."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, mcp, examples = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client

function = "55000000-0000-4000-8000-000000000001"


def proposal(params, result, *, capability=None):
    payload = {"interface": {"params": params, "result": result},
               "effects": [], "body": ["arg", 0]}
    if capability is not None:
        payload["capabilities"] = {"synthetic.test": capability}
    return {"changes": [{"op": "graph.create", "args": {
        "id": function, "kind": "function", "payload": payload}}]}


def command(db, verb, request, *, failure=False):
    response = subprocess.run([cli, verb, db, "--policy", "tested"],
                              input=json.dumps(request), text=True, capture_output=True,
                              timeout=30)
    assert response.returncode == int(failure), response
    return json.loads(response.stderr if failure else response.stdout)


def check(error, field, path):
    assert error["error"] == "type" and error["node"] == function, error
    assert error["message"] == "unsupported type 'int'", error
    assert error["location"]["field"] == field and error["location"]["path"] == path, error


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "interface.sqlite"
    cases = [
        (proposal(["int"], "i64"), "interface.params", "/0"),
        (proposal(["i64", "int"], "i64"), "interface.params", "/1"),
        (proposal(["i64"], "int"), "interface.result", ""),
        # Preserve the parser's pre-existing order (result first).
        (proposal(["int"], "int"), "interface.result", ""),
        # A non-function CallInterface maintains relative field names.
        (proposal(["i64"], "i64", capability={"params": ["int"], "result": "i64"}), "params", "/0"),
        (proposal(["i64"], "i64", capability={"params": ["i64"], "result": "int"}), "result", ""),
    ]
    with Client(mcp, db, "--structured-only") as client:
        for request, field, path in cases:
            check(command(db, "preview", request, failure=True), field, path)
            check(client.call("preview", error=True, **request), field, path)
    # All rejected previews leave a fresh store that can stage and verify a valid implementation.
    checked = proposal(["i64"], "i64")
    checked["changes"].append({"op": "graph.add_test", "args": {
        "id": "55000000-0000-4000-8000-000000000002",
        "subject": function, "args": [17], "expected": 17}})
    plan = command(db, "preview", checked)
    committed = command(db, "apply", {**checked, "if_review": plan["review"]})
    assert committed["ok"] and committed["obligations"] == 1, committed
