"""Exhaust finite input domains in the worker and check paired proofs after callee edits."""

import argparse
import itertools
import random
import sys
import tempfile
from pathlib import Path
from uuid import NAMESPACE_URL, uuid5

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
parser.add_argument("--rounds", type=int, default=10)
parser.add_argument("--seed", type=int, default=1249)
settings = parser.parse_args()
rng = random.Random(settings.seed)
inputs = list(itertools.product((False, True), repeat=3))
a, b, c = (["arg", n] for n in range(3))
local = ["local", 0]


def expression(depth, writer):
    if not depth:
        return rng.choice([0, 1, -1, 42, 2**63 - 1, -(2**63), rng.randrange(-128, 128)])
    flag = rng.choice([a, b, c])
    x, y = (expression(depth - 1, writer) for _ in range(2))
    choices = [
        ["if", flag, x, y],
        ["add", x, y],
        ["mul", x, y],
        ["sub", x, y],
        ["bit_xor", x, y],
        ["div", x, ["if", flag, 0, 1]],
        ["let", x, ["add", local, y]],
        ["fold", 2, ["if", flag, 2, 0], x, ["sub", local, y]],
        ["assert", flag, x],
    ]
    if writer:
        choices.append(["emit", ["bit_and", x, 255]])
    return rng.choice(choices)


def pair(number):
    mode = number % 10
    writer = mode in (1, 2, 4, 6, 8)
    x = expression(2, writer)
    emit = ["emit", ["if", b, 65, 66]]
    fail = ["assert", False, 0]
    cases = [
        (["add", x, 1], ["sub", x, -1]),
        (["let", emit, x], ["let", ["emit", 65], x]),
        (["let", emit, fail], fail),
        (["if", a, ["div", 2, 0], x], ["if", a, fail, x]),
        (["let", emit, 0], 0),
        (x, ["add", x, 1]),  # caller ignores both successful returns
        (["let", x, emit], ["let", emit, x]),
        (["if", c, 0, x], ["if", c, 1, x]),
        (x, ["let", x, ["bit_xor", local, 0]]),
        (expression(3, writer), expression(3, writer)),
    ]
    first, second = cases[mode]
    helper, root = (str(uuid5(NAMESPACE_URL, f"pair-{number}-{key}")) for key in ("h", "r"))
    site = ["call", helper, c, a, b]
    if mode == 5:
        site = ["let", site, 0]
    if writer:
        site = ["let", ["emit", 48], site]
    signature = {
        "interface": {"params": ["bool"] * 3, "result": "i64"},
        "effects": ["output"] if writer else [],
    }
    return helper, root, dict(signature, body=first), dict(signature, body=site), second


def observe(client, node, view):
    # A worker guard is an observation too. Exclude only the diagnostic site.
    rows = []
    for args in inputs:
        reply = client.rpc(
            "tools/call",
            {
                "name": "graph.execute",
                "arguments": {"id": node, "args": list(args), "snapshot": view},
            },
        )
        result = reply["structuredContent"]
        if reply["isError"]:
            assert result["error"] in ("assertion", "division"), result
            rows.append(("guard", result["error"]))
        else:
            rows.append(("return", result["result"], result.get("output", {}).get("data")))
    return rows


def observed(side):
    if "guard" in side:
        return ("guard", side["guard"])
    return ("return", side["result"], side.get("output"))


def run(server, db):
    pairs = [pair(i) for i in range(settings.rounds)]
    with Client(server, db, "--allow-spec-changes", "--structured-only") as client:
        call = client.call

        def publish(changes):
            # Keep setup within the session's call limit even on fast hosts.
            # Each phase still publishes exactly one snapshot.
            tx = call("begin")["tx"]
            for start in range(0, len(changes), 128):
                call("batch", tx=tx, changes=changes[start : start + 128], summary_only=True)
            return call("commit", tx=tx)["committed"]

        old = publish(
            [
                {"op": "graph.create", "args": {"id": node, "kind": "function", "payload": payload}}
                for helper, root, leaf, caller, _ in pairs
                for node, payload in ((helper, leaf), (root, caller))
            ]
        )
        for _, root, *_ in pairs:
            assert call("equivalence", id=root, target=root)["status"] == "proven"
        new = publish(
            [
                {"op": "graph.mutate", "args": {"id": helper, "body": body}}
                for helper, _, _, _, body in pairs
            ]
        )
        answers = {}
        for _, root, *_ in pairs:
            before = observe(client, root, old)
            after = observe(client, root, new)
            mismatch = next((i for i in range(len(inputs)) if before[i] != after[i]), None)
            request = {"id": root, "from": old, "snapshot": new}
            result = call("equivalence", **request, error=mismatch is not None)
            assert result["status"] == ("disproven" if mismatch is not None else "proven"), result
            if mismatch is not None:
                witness = result["details"]["counterexample"]
                assert witness["canonical"] and witness["args"] == list(inputs[mismatch])
                assert observed(witness["left"]) == before[mismatch]
                assert observed(witness["right"]) == after[mismatch]
            answers[root] = result

    for cached, flags in ((True, []), (False, ["--no-cache"])):
        with Client(server, db, "--structured-only", *flags) as check:
            for node, cold in answers.items():
                request = {"id": node, "from": old, "snapshot": new, "verbose": True}
                result = check.call("equivalence", **request, error=not cold["ok"])
                for key in ("status", "key", "details", "before", "snapshot"):
                    assert result[key] == cold[key], (key, result, cold)
                stats = result["stats"]
                assert stats["compilation_executions"] == stats["jit_links"] == 0
                assert (stats["queries"]["equivalence"]["executed"] == 0) == cached
                if cached:
                    assert stats["solver_checks"] == 0
    print(
        settings.rounds,
        "pairs,",
        len(inputs) * len(pairs) * 2,
        "worker observations,",
        sum(x["ok"] for x in answers.values()),
        "equivalent pairs",
    )


with tempfile.TemporaryDirectory() as work:
    run(settings.bin / "graph-mcp", Path(work) / "equivalence.sqlite")
