"""Discover a dataflow plan, prove it, then replay it without the catalog."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

EXAMPLES = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(EXAMPLES))
sys.path.insert(0, str(EXAMPLES / "stdlib"))
from agent import Client
from verified import HIGH, LOW, RESULT, all_of, historical_document as document

SPEC = "--allow-spec-changes"
FLAGS = ("--structured-only", "--jobs", "2", SPEC, "--policy", "tested")


def command(*args, data=b""):
    try:
        return json.loads(subprocess.check_output(list(map(str, args)), timeout=180, input=data))
    except subprocess.CalledProcessError as error:
        # A rejected review writes its structured diagnostics to stdout.
        raise AssertionError((args, error.returncode, error.output[:2000])) from error


def install(cli, database, root):
    sources = root / "sources.json"
    built = command(cli, "stdlib", "build", root / "catalog", "--config", sources, "--jobs", "2")
    result = command(
        cli,
        "package",
        "install",
        database,
        "--manifest",
        EXAMPLES / "stdlib" / "all.json",
        "--packages",
        sources,
        *FLAGS[1:],
    )
    assert result["verification"]["ok"]
    sources.unlink()
    return built["index"]


def compose(client, request, **args):
    return client.call("stdlib.compose", request=request, verbose=True, **args)


def stage(client, program, commit=False):
    assert program["status"] == "compatible", program
    assert {e["status"] for e in program["evidence"]} == {"proven", "passed"}
    tx = client.call("begin")["tx"]
    batch = {"tx": tx, "changes": program["changes"]}
    review = client.call("preview", **batch)
    client.call("batch", **batch, if_review=review["review"])
    if commit:
        assert client.call("commit", tx=tx)["ok"]
    return tx


def check_document(client):
    spec = document()
    planned = compose(client, spec)
    assert planned["status"] == "compatible", planned
    assert planned["strategy"] == "dataflow" and not planned["obligations"], planned
    assert [s["key"] for s in planned["steps"]] == [
        "io.small_file",
        "string.ascii_window",
        "json.parse_id",
        "json.validate_id",
    ]
    assert [c["step"] for c in planned["connections"]] == [1, 2, 3, 3, 3]
    assert [c["args"]["kind"] for c in planned["changes"]] == [
        "function",
        "contract",
        "test",
        "environment",
    ]
    manifest = planned["resolution"]["manifest"]
    assert manifest["format"] == "graphc.resolution/3"
    assert manifest["bounds"] == planned["resource_evidence"]
    assert planned["resources"]["allocations"]["upper"] == 0
    assert manifest["request"]["steps"] == spec["steps"]
    assert manifest["contract"]["artifact"] == planned["evidence"][0]["evidence"]
    assert all(len(s["evidence"]) >= 2 for s in manifest["steps"])
    warm = compose(client, spec)
    for field in ("entry", "resolution", "steps", "evidence", "changes"):
        assert warm[field] == planned[field]
    for stats in (warm["stats"], warm["plan_stats"]):
        assert stats["solver_checks"] == stats["test_executions"] == 0
    assert not compose(client, dict(spec, effects=[]))["changes"]
    invalid = compose(client, dict(spec, ensures=["is_ok", RESULT]))
    assert invalid["status"] == "unknown" and not invalid["changes"]
    stage(client, planned, commit=True)
    tested = [
        (b'{"id":0}', 0, 0, {"ok": {"id": 0}}),
        (b'{"id":7}', 8, 20, {"error": 2}),
        (b'{"id":10}', 12, 8, {"error": 2}),
        (b'{"id":999}', 100, 999, {"ok": {"id": 999}}),
        (b'{"id":999}', 100, 998, {"error": 2}),
    ]
    for bad in (
        b"",
        b"{}",
        b'{"id":01}',
        b'{"id":9}\n',
        b'{"id":\xff}',
        b'{"ID":2}',
        b'{"id":1000}',
        b'{"id":-1}',
        b'{"id":1.0}',
        b'{"id":2,"id":2}',
    ):
        tested.append((bad, -10000, 10000, {"error": 1}))
    for data, lo, hi, expected in tested:
        answer = client.call(
            "execute", id=planned["entry"], args=[lo, hi], input={"hex": data.hex()}
        )
        assert answer["result"] == expected, (data, answer)
        assert answer["stats"]["solver_checks"] == 0
        assert answer["stats"]["test_executions"] == 0
    return planned, len(tested)


def replay(client, plan):
    entry = plan["entry"]
    replayed = client.call("stdlib.specialize", request={"resolution": plan["resolution"]})
    assert replayed["replayed"] and replayed["entry"] == entry and not replayed["changes"]
    code = client.call("compile", id=entry, verbose=True)
    assert code["resolutions"] == replayed["selections"]
    steps = code["resolutions"][0]["steps"]
    assert [s["wiring"] for s in steps] == document()["steps"]
    return code


def check_inference(client):
    a, b, c = LOW, HIGH, ["arg", 2]
    domain = all_of([pred for x in (a, b, c) for pred in (["ge", x, -100], ["le", x, 100])])
    shared = ["add", a, b]
    diff = ["sub", ["add", shared, c], ["sub", shared, c]]
    request = {
        "params": ["i64"] * 3,
        "output": "i64",
        "requires": domain,
        "effects": [],
        "ensures": ["eq", RESULT, diff],
        "test": {"args": [7, 42, -4], "expected": -8},
    }
    plan = compose(client, request)
    assert plan["status"] == "compatible" and plan["strategy"] == "dataflow", plan
    wiring = plan["resolution"]["manifest"]["request"]["steps"]
    assert len(wiring) == 4 and wiring[1]["args"] == wiring[2]["args"] == [["step", 0], c]
    assert wiring[3]["args"] == [["step", 1], ["step", 2]]
    assert len(plan["changes"]) == 4 and not plan["obligations"]
    tx = stage(client, plan)
    rng = random.Random(8771)
    cases = [[rng.randint(-100, 100) for _ in range(3)] for _ in range(128)]
    actual = client.call("execute", tx=tx, id=plan["entry"], inputs=cases)
    assert actual["results"] == [2 * z for _, _, z in cases]
    client.call("abort", tx=tx)
    return len(cases)


def check_branch(client):
    # The denominator is -1 only on the executed branch. The overflow case
    # reaches the fallback, so the call's precondition holds at every site.
    guard = ["arg", 1]
    divide = {
        "args": [LOW, ["literal", "i64", -1]],
        "capability": "math.divide",
        "when": guard,
        "otherwise": LOW,
    }
    minimum = -(2**63)
    request = {
        "params": ["i64", "bool"],
        "output": "i64",
        "effects": [],
        "steps": [divide],
        "requires": ["or", ["not", guard], ["ne", LOW, minimum]],
        "ensures": ["eq", RESULT, ["if", guard, ["sub", 0, LOW], LOW]],
        "test": {"args": [minimum, False], "expected": minimum},
    }
    plan = compose(client, request)
    tx = stage(client, plan)
    cases = [[minimum, False], [17, True], [17, False]]
    result = client.call("execute", tx=tx, id=plan["entry"], inputs=cases)
    assert result["results"] == [minimum, -17, 17]
    client.call("abort", tx=tx)
    for policy in ({"requires": True}, {"requires": False}, {"requires": ["lt", LOW, LOW]}):
        failed = compose(client, request | policy)
        assert failed["status"] != "compatible" and not failed["changes"]
    # Even a structural plan may not hide the denominator obligation.
    unchecked = {k: v for k, v in request.items() if k not in ("requires", "ensures", "test")}
    assert not compose(client, unchecked)["changes"]
    for args in ([["step", 0]], [["arg", 2]], [["call", "bad"]], [["literal", "bytes", {}]]):
        bad = dict(request, steps=[dict(divide, args=args)])
        error = client.call("stdlib.compose", request=bad, error=True)
        assert error["error"] == "composition", error
    stale = dict(request, steps=[dict(divide, properties=["identity"])])
    assert not compose(client, stale)["changes"]
    # A selected value can have a conditional producer. The second call
    # executes afterwards, and its own precondition is still mandatory.
    earlier = request | {
        "result_step": 0,
        "steps": [divide, dict(divide, args=[["step", 0], ["literal", "i64", 1]])],
    }
    selected = compose(client, earlier)
    tx = stage(client, selected)
    assert selected["resolution"]["manifest"]["format"] == "graphc.resolution/4"
    actual = client.call("execute", tx=tx, id=selected["entry"], inputs=cases)
    assert actual["results"] == [minimum, -17, 17]
    client.call("abort", tx=tx)
    unsafe = dict(divide, args=[LOW, ["literal", "i64", 0]])
    assert not compose(client, earlier | {"steps": [divide, unsafe]})["changes"]
    for bad in (dict(request, result_step=1), dict(request, result_step=2**63)):
        assert client.call("stdlib.compose", request=bad, error=True)["error"] == "composition"
    no_steps = {"params": ["i64"], "output": "i64", "result_step": 0}
    assert client.call("stdlib.compose", request=no_steps, error=True)["error"] == "field"

    # A generated status branch establishes the next callee's domain.
    # Even on an early error the deferred call needs a proved precondition.
    def quotient(left, right):
        return {"capability": "math.divide", "args": [left, right]}

    one = ["literal", "i64", 1]
    zero = ["literal", "i64", 0]
    first = quotient(LOW, one)
    last = quotient(["literal", "i64", 10], ["step", 0])
    cleanup = quotient(one, one) | {"expect": 1}
    checked = {
        "params": ["i64"],
        "output": {"ok": "i64", "error": "i64"},
        "recovery": {"format": "graphc.obligations/1", "operations": {}},
        "steps": [first | {"expect": 2, "defer": cleanup}, last],
        "ensures": [
            "if",
            ["eq", LOW, 2],
            ["if", ["is_ok", RESULT], ["eq", ["unwrap", RESULT], 5], False],
            ["if", ["is_ok", RESULT], False, ["eq", ["unwrap_error", RESULT], LOW]],
        ],
        "constraints": {"allocations": 0},
        "test": {"args": [2], "expected": {"ok": 5}},
    }
    plan = compose(client, checked)
    tx = stage(client, plan)
    assert plan["compatibility_scope"] == "checked_contract" and not plan["obligations"]
    assert plan["resolution"]["manifest"]["bounds"] == plan["resource_evidence"]
    result = client.call("execute", tx=tx, id=plan["entry"], inputs=[[2], [0], [3]])
    assert result["results"] == [{"ok": 5}, {"error": 0}, {"error": 3}]
    client.call("abort", tx=tx)
    for step in (
        first | {"expect": 0},
        first | {"expect": 2, "defer": quotient(one, zero) | {"expect": 1}},
    ):
        assert not compose(client, checked | {"steps": [step, last]})["changes"]


def check_views(client):
    # The vector and Unicode proofs quantify over a free index in addition
    # to the loop induction hypothesis. The worker executes many more than
    # the 64 iterations available to bounded formula expansion.
    for capability, examples, expected in [
        (
            "collection.first_below",
            [[[4] * 1024 + [2, 0], 3], [[], 1], [[1, 2, 3], 0]],
            [1024, 0, 3],
        ),
        ("string.ascii_prefix", [["abcé"], ["a" * 800 + "🌍"], ["東京"], ["ok"]], [3, 800, 0, 2]),
    ]:
        evidence = client.call("stdlib.get_evidence", capability=capability, verbose=True)["items"][
            0
        ]
        proof = next(p for p in evidence["records"] if p["method"] == "formal_proof")
        assert proof["status"] == "proven" and "invariant" in proof["statement"]
        actual = client.call("execute", id=evidence["subject"], inputs=examples)
        assert actual["results"] == expected
    # Borrow the same owner twice, then pass the two lengths to a separate
    # checked operation. No ownership token appears in the application data.
    view = {"vector": "i64"}
    index = {"capability": "collection.first_below", "args": [LOW, HIGH]}
    req = {
        "params": [view, "i64"],
        "output": "i64",
        "effects": ["memory.read"],
        "steps": [
            index,
            index,
            {"capability": "math.checked_sub", "args": [["step", 0], ["step", 1]]},
        ],
        "ensures": ["eq", RESULT, 0],
        "test": {"args": [[1, 2], 1], "expected": 0},
    }
    plan = compose(client, req)
    tx = stage(client, plan)
    assert [e["transfer"] for e in plan["connections"]].count("borrow") == 2
    answer = client.call("execute", id=plan["entry"], tx=tx, args=[[3, 1, 7], 2])
    assert answer["result"] == 0
    client.call("abort", tx=tx)
    move = {"capability": "collection.sort", "args": [LOW]}
    duplicated = compose(client, {"params": [view], "output": view, "steps": [move, move]})
    assert not duplicated["changes"] and duplicated["obligations"][0]["detail"]["error"] == "moved"
    consumed = compose(
        client,
        {
            "params": [view],
            "output": view,
            "result_step": 0,
            "steps": [move, dict(move, args=[["step", 0]])],
        },
    )
    assert not consumed["changes"] and consumed["obligations"][0]["detail"]["error"] == "moved"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    cli, mcp = args.bin / "graphc", args.bin / "graph-mcp"
    with tempfile.TemporaryDirectory() as working:
        root = Path(working)
        db = root / "program.sqlite"
        index = install(cli, db, root)
        with Client(mcp, db, *FLAGS) as client:
            check_branch(client)
            cases = check_inference(client)
            check_views(client)
            plan, snapshots = check_document(client)
            built = replay(client, plan)
        data = b'{"id":108}'
        result = command(
            cli,
            "run",
            db,
            "--root",
            plan["entry"],
            "--policy",
            "tested",
            "--stdin",
            "--",
            100,
            200,
            data=data,
        )
        assert result["result"] == {"ok": {"id": 108}}
        with Client(mcp, db, *FLAGS) as client:
            warm = replay(client, plan)
        with Client(mcp, db, *FLAGS, "--no-cache") as client:
            fresh = replay(client, plan)
        for key in ("items", "resolutions"):
            assert built[key] == warm[key] == fresh[key]
        for key in ("solver_checks", "test_executions", "compilation_executions"):
            assert warm["stats"][key] == 0 and fresh["stats"][key] > 0
        assert fresh["stats"]["query_reused"] == 0
        print(
            json.dumps(
                {
                    "index": index,
                    "input_files": snapshots + 1,
                    "arithmetic_cases": cases,
                    "proof": plan["evidence"][0]["evidence"],
                    "entry": plan["entry"],
                }
            )
        )


if __name__ == "__main__":
    main()
