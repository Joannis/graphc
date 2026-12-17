"""Differential checks for graph rewrites on warm and cache-disabled workers."""

import argparse
import random
import sys
import tempfile
from pathlib import Path

from semantic_merge import CASES, evaluate, generate

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import ARG, Client, function

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
parser.add_argument("--rounds", type=int, default=8)
options = parser.parse_args()
server = options.bin / "graph-mcp"
a, b = ARG, ["arg", 1]
v, i, outer = ["local", 0], ["local", 1], ["local", 2]
spec = "--allow-spec-changes"


def add(call, tx, body, arity=1, **extra):
    fn = {**function(body), "interface": {"params": ["i64"] * arity, "result": "i64"}, **extra}
    return call("create", tx=tx, kind="function", payload=fn)["id"]


def sites(call, node, **view):
    return {
        row["path"]: row["expression_id"]
        for row in call("expressions", id=node, limit=100, **view)["items"]
    }


def body(call, node, **view):
    return call("query", id=node, fields=["body"], **view)["body"]


def compare(warm, fresh, node, args, **extra):
    results = []
    for call in (warm, fresh):
        actual = call("execute", id=node, args=args, **extra)
        results.append((actual["result"], actual.get("output", {}).get("data")))
    assert results[0] == results[1], results
    return results[0]


def check_evidence(warm, fresh):
    stable = warm("verify", verbose=True)
    cold = fresh("verify", verbose=True)
    assert stable["snapshot"] == cold["snapshot"]
    assert stable["stats"]["test_executions"] == stable["stats"]["compilation_executions"] == 0
    assert cold["stats"]["test_executions"] > 0
    assert cold["results"] == stable["results"]


def migrate(call, steps):
    tx = call("begin")["tx"]
    plan = call("refactor", steps=steps, tx=tx)
    assert plan["verified"] and not plan["staged"] and call("diff", tx=tx)["total"] == 0
    adopted = call("stage_review", tx=tx, review=plan["review"])
    assert adopted["snapshot"] == plan["snapshot"] and adopted["staged"]
    assert adopted["verification"]["stats"]["test_executions"] == 0
    final = call("commit", tx=tx)
    assert final["snapshot"] == plan["snapshot"] and final["stats"]["test_executions"] == 0
    return plan


def effects(warm, fresh):
    tx = warm("begin")["tx"]
    op = "meter.read"
    caps = {op: {"params": ["i64"], "result": "i64"}}
    # The first argument is used three times, the last never. Both binding
    # forms in the callee and the caller exercise de Bruijn renumbering.
    step = ["add", ["add", v, i], ["add", a, outer]]
    leaf = add(warm, tx, ["let", b, ["fold", 2, 2, a, step]], arity=3)
    reads = [["external", op, ["add", v, offset]] for offset in (1, 2)]
    site = ["call", leaf, *reads, ["emit", ["add", v, 3]]]
    work = add(warm, tx, ["let", a, site], effects=["output"], capabilities=caps)
    root = add(warm, tx, ["call", work, a], effects=["output"], capabilities=caps)
    unused = add(warm, tx, a, capabilities=caps)
    replay = {
        "format": "graphc.replay/1",
        "capabilities": caps,
        "calls": [
            {"case": 0, "name": op, "args": [arg], "result": result}
            for arg, result in [(65, 5), (66, 7)]
        ],
    }
    warm(
        "add_test", tx=tx, subject=root, args=[64], expected=30, expected_output="C", replay=replay
    )
    base = warm("commit", tx=tx)["committed"]

    def inspect():
        rows = warm("find", mode="capability", capability=op)
        assert rows["direct"] == 1
        assert {r["id"]: r["distance"] for r in rows["items"]} == {root: 1, work: 0}
        assert warm("find", capability=op, id=unused)["total"] == 0
        assert compare(warm, fresh, root, [64], replay=replay) == (30, "C")
        check_evidence(warm, fresh)

    inspect()
    old = sites(warm, work)
    consumers = warm("find", mode="callers", target=leaf)
    assert {r["id"]: r["distance"] for r in consumers["items"]} == {root: 2, work: 1}
    change = migrate(warm, [{"action": "signature", "id": leaf, "params": [1, 0]}])
    assert change["steps"][0]["calls"] == 1
    assert change["verification"]["stats"]["external_replayed"] == 2
    assert change["verification"]["stats"]["external_calls"] == 0
    moved = sites(warm, work)
    assert moved["/2/2/2/2"] == old["/2"]
    assert moved["/2/1"] == old["/2/2"] and moved["/2/2/1"] == old["/2/3"]
    assert moved["/2/2/2/1"] == old["/2/4"]
    inspect()
    inline = {"action": "inline", "target": leaf, "expect": 1}
    result = migrate(warm, [inline, {"action": "prune", "ids": [leaf], "expect": 1}])
    assert result["steps"][1]["removed"] == 1
    assert sites(warm, work)["/2/2/2/2"] == old["/2"]
    assert warm("find", target=leaf)["total"] == 0
    assert warm("find", snapshot=base, target=leaf)["total"] == 1
    inspect()
    # Extract the effect itself, checking the precise helper interface.
    result = migrate(
        warm,
        [
            {
                "action": "extract",
                "capability": op,
                "name": "reading",
                "pattern": ["external", op, {"bind": "input"}],
                "expect": 2,
            }
        ],
    )
    assert result["steps"][0]["signature"]["capabilities"] == caps
    direct = result["steps"][0]["helper"]["id"]
    uses = warm("find", mode="capability", capability=op)
    assert {r["id"]: r["distance"] for r in uses["items"]} == {root: 2, work: 1, direct: 0}
    assert compare(warm, fresh, root, [64], replay=replay) == (30, "C")
    check_evidence(warm, fresh)


def scopes(warm, fresh):
    tx = warm("begin")["tx"]
    target = add(warm, tx, ["let", a, ["mul", v, 2]])
    rule = {
        "action": "replace",
        "id": target,
        "pattern": ["mul", {"bind": "x"}, 2],
        "replacement": ["let", 99, ["add", {"use": "x"}, {"use": "x"}]],
    }
    trapped = add(warm, tx, ["let", 77, ["let", 2, v]])
    branch = add(warm, tx, ["if", ["eq", a, 0], 0, ["div", 10, a]])
    nested = add(warm, tx, ["add", ["add", a, 1], 1])
    fold = ["fold", 2, 2, v, ["add", ["add", v, outer], i]]
    first = add(warm, tx, ["let", a, fold])
    second = add(warm, tx, ["let", ["mul", a, 2], fold])
    for subject, value in [(target, 8), (first, 13), (second, 25)]:
        warm("add_test", tx=tx, subject=subject, args=[4], expected=value)
    warm("commit", tx=tx)
    for step, code in [
        (
            dict(rule, id=trapped, pattern=["let", 2, {"bind": "x"}], replacement={"use": "x"}),
            "scope",
        ),
        (
            dict(
                action="extract",
                id=branch,
                name="unsafe",
                pattern=["if", {"any": True}, 0, {"bind": "value"}],
            ),
            "order",
        ),
        (dict(rule, id=nested, pattern=["add", {"bind": "x"}, 1]), "overlap"),
        (dict(rule, id=nested, pattern=1, replacement=True), "type"),
    ]:
        assert warm("refactor", steps=[step], error=True)["error"] == code
    for overlap, path in (("outermost", ""), ("innermost", "/1")):
        tx = warm("begin")["tx"]
        edit = dict(
            rule,
            id=nested,
            pattern=["add", {"bind": "x"}, 1],
            replacement=["sub", {"use": "x"}, -1],
            overlap=overlap,
        )
        warm("refactor", steps=[edit], tx=tx, preview=False)
        assert warm("find", operation="sub", id=nested, tx=tx)["items"][0]["path"] == path
        warm("abort", tx=tx)
    old = sites(warm, target)
    migrate(warm, [rule])
    new = sites(warm, target)
    assert new["/2"] == old["/2"] and new["/2/2/1"] == old["/2/1"]
    assert len(set(new.values())) == len(new)
    assert body(warm, target) == ["let", a, ["let", 99, ["add", i, i]]]
    assert compare(warm, fresh, target, [4]) == (8, None)
    matches = warm("find", mode="duplicates", operation="fold")["items"]
    assert len(matches) == 1 and matches[0]["functions"] == 2
    group = matches[0]["group"]
    old = sites(warm, first)
    info = migrate(warm, [{"action": "extract", "group": group, "name": "step", "expect": 2}])
    helper = info["steps"][0]["helper"]["id"]
    assert body(warm, first) == ["let", a, ["call", helper, v]]
    assert body(warm, helper) == ["fold", 2, 2, a, ["add", ["add", v, a], i]]
    assert old["/2/3"] == sites(warm, first)["/2/2"]
    assert compare(warm, fresh, first, [6]) == (19, None)
    assert compare(warm, fresh, second, [6]) == (37, None)
    check_evidence(warm, fresh)


def nested_calls(warm, fresh):
    tx = warm("begin")["tx"]
    leaf = add(warm, tx, ["add", a, 1])
    nested = add(warm, tx, ["call", leaf, ["call", leaf, a]])
    divide = add(warm, tx, a, arity=2)
    guard = add(warm, tx, ["call", divide, a, ["div", 100, a]])
    for node, result in [(nested, 9), (guard, 7)]:
        warm("add_test", tx=tx, subject=node, args=[7], expected=result)
    warm("commit", tx=tx)
    before = warm("execute", id=guard, args=[0], error=True)["error"]
    step = {
        "action": "signature",
        "id": leaf,
        "params": [{"from": 0, "type": "i32"}],
        "result": "i32",
    }
    original = sites(warm, nested)
    migrate(warm, [step, {"action": "signature", "id": divide, "params": [0]}])
    assert body(warm, leaf) == ["cast", "i32", ["add", ["cast", "i64", a], 1]]
    assert compare(warm, fresh, nested, [11]) == (13, None)
    for call in (warm, fresh):
        assert call("execute", id=guard, args=[0], error=True)["error"] == before
    for identity in original.values():
        assert identity in sites(warm, nested).values()
    check_evidence(warm, fresh)
    migrate(warm, [{"action": "inline", "target": leaf, "expect": 2}])
    assert warm("find", id=nested, operation="call")["total"] == 0
    assert compare(warm, fresh, nested, [12]) == (14, None)
    check_evidence(warm, fresh)


def generated_callers(warm, fresh, seeds):
    tx = warm("begin")["tx"]
    # f(a,b,unused) = a + 2*a*b + 1 in wrapping arithmetic. Parameter
    # reads in the loop occur under three additional local bindings.
    recurrence = ["add", ["add", v, ["mul", a, outer]], i]
    leaf = add(warm, tx, ["let", b, ["fold", 2, 2, a, recurrence]], arity=3)
    expected = {}
    for seed in seeds:
        rng = random.Random(26639 + seed)
        initial = generate(rng)
        temp = generate(rng, 2, 2)
        left, right, unused = (generate(rng, 2, 3) for _ in range(3))
        step = ["let", temp, ["call", leaf, left, right, unused]]
        node = add(warm, tx, ["fold", 2, 2, initial, step])
        values = []
        for x in CASES:
            state = evaluate(initial, x)
            for n in range(2):
                scope = (evaluate(temp, x, (state, n)), state, n)
                lval = evaluate(left, x, scope)
                rval = evaluate(right, x, scope)
                state = (lval + 2 * lval * rval + 1 + 2**63) % 2**64 - 2**63
            values.append(state)
        expected[node] = values
        warm("add_test", tx=tx, subject=node, args=[CASES[0]], expected=values[0])
    warm("commit", tx=tx)
    inputs = [[x] for x in CASES]
    for node, values in expected.items():
        assert warm("execute", id=node, inputs=inputs)["results"] == values
    migrate(
        warm,
        [
            {"action": "signature", "id": leaf, "params": [1, 0]},
            {"action": "inline", "target": leaf, "expect": len(expected)},
            {"action": "prune", "ids": [leaf]},
        ],
    )
    check_evidence(warm, fresh)
    for node, values in expected.items():
        for call in (warm, fresh):
            assert call("execute", id=node, inputs=inputs)["results"] == values


with tempfile.TemporaryDirectory() as work:
    for case in (effects, scopes, nested_calls):
        db = Path(work) / (case.__name__ + ".sqlite")
        with Client(server, db, spec) as normal, Client(server, db, "--no-cache") as oracle:
            case(normal.call, oracle.call)
    for start in range(0, options.rounds, 16):
        db = Path(work) / f"generated-{start}.sqlite"
        with (
            Client(server, db, spec, "-O2") as normal,
            Client(server, db, "--no-cache", "-O2") as oracle,
        ):
            generated_callers(
                normal.call, oracle.call, range(start, min(start + 16, options.rounds))
            )
    print(f"{options.rounds} generated callers, {options.rounds * len(CASES)} oracle cases")
