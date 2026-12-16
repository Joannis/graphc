#!/usr/bin/env python3
"""Exercise mixed layouts, effects, fixtures and reverts on both snapshot representations."""

import argparse
import json
import random
import sys
import tempfile
from dataclasses import dataclass, replace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import ARG, RESULT, Client, contract, function


def uuid(n):
    return f"56000000-0000-4000-8000-{n:012d}"


NORM, MAIN, SENTINEL, NORM_SPEC, MAIN_SPEC, UNIT, INTEGRATION, PROPERTY, CONTROL, PROOF = map(
    uuid, range(10)
)
LABEL, ROW, BIAS = map(uuid, (10, 11, 12))
I = "i64"
MIN, MAX = -(1 << 63), (1 << 63) - 1
LIMITS = [MIN, -1, 0, 1, 2, MAX - 1, MAX]


def field(value, name):
    return ["field", value, name]


def signed(x):
    return (x + (1 << 63)) % (1 << 64) - (1 << 63)


def fn(params, result, body, reads):
    return {
        "interface": {"params": params, "result": result},
        "body": body,
        "effects": ["input"] if reads else [],
    }


@dataclass(frozen=True)
class Program:
    width: int = 3
    bias: int = 7
    reverse: bool = False
    reads: bool = True
    extra: bool = False
    subtract: bool = False
    data: str = "ff00"
    seed: int = 99
    reject: bool = False
    indirect: bool = True

    def arguments(self, i):
        rows = [
            {"enabled": (i + j) % 4 != 0, "reading": LIMITS[(i + 2 * j) % len(LIMITS)]}
            for j in range(self.width)
        ]
        if self.extra:
            for j, row in enumerate(rows):
                row.update(calibrated=(i + j) % 3 == 0)
        return [rows, LIMITS[(i * 3) % len(LIMITS)]]

    def oracle(self, args):
        rows, threshold = args
        delta = bytes.fromhex(self.data)[0] if self.reads and self.data else 0
        state = {
            "count": 0,
            "alerts": 0,
            "total": 0,
            "last": {"error": "skip"},
            "events": ["skip"] * len(rows),
        }
        for i, row in enumerate(rows):
            if not row["enabled"]:
                continue
            if row["reading"] < 0:
                state["events"][i] = "bad"
                state["last"] = {"error": "bad"}
                continue
            value = signed(row["reading"] + self.bias + delta)
            state["count"] += 1
            state["alerts"] += int(value >= threshold)
            state["total"] = signed(state["total"] + value)
            state["events"][i] = "good"
            state["last"] = {"ok": value}
        return state

    def nodes(self):
        names = ["bad", "skip", "good"]
        label = {"enum": names[::-1] if self.reverse else names}
        raw = {"record": {"enabled": "bool", "reading": I}}
        if self.extra:
            raw["record"]["calibrated"] = "bool"
        # Direct and indirect descriptions have the same behavior. Keep the
        # shared definitions around even when no function reads them.
        yield LABEL, "type", {"format": "graphc.type/1", "layout": label}
        yield ROW, "type", {"format": "graphc.type/1", "layout": raw}
        yield (
            BIAS,
            "constant",
            {
                "format": "graphc.constant/1",
                "resources": {"type": I, "value": self.bias},
            },
        )
        if self.indirect:
            label, raw = {"ref": LABEL}, {"ref": ROW}
        outcome = {"ok": I, "error": label}
        rows = {"array": raw, "length": self.width}
        state = {
            "record": {
                "alerts": I,
                "count": I,
                "events": {"array": label, "length": self.width},
                "last": outcome,
                "total": I,
            }
        }
        start = {
            "count": 0,
            "alerts": 0,
            "total": 0,
            "last": {"error": "skip"},
            "events": ["skip"] * self.width,
        }
        bias = ["const", BIAS] if self.indirect else self.bias
        adjusted = ["sub", ARG, ["sub", 0, bias]] if self.subtract else ["add", ARG, bias]
        if self.reads:
            delta = ["if", ["gt", ["input_length"], 0], ["byte", 0], 0]
            adjusted = ["add", adjusted, delta]
        normal = [
            "if",
            ["lt", ARG, 0],
            ["error", I, ["literal", label, "bad"]],
            ["ok", label, adjusted],
        ]
        yield NORM, "function", fn([I], outcome, normal, self.reads)
        value, previous, index = (["local", i] for i in range(3))
        item = ["at", ARG, previous]
        valid = ["is_ok", value]
        word = ["unwrap", value]
        event = ["if", valid, ["literal", label, "good"], ["unwrap_error", value]]
        updated = [
            "record",
            {
                "count": ["add", field(previous, "count"), ["if", valid, 1, 0]],
                "alerts": [
                    "add",
                    field(previous, "alerts"),
                    ["if", valid, ["if", ["ge", word, ["arg", 1]], 1, 0], 0],
                ],
                "events": ["put", field(previous, "events"), index, event],
                "last": value,
                "total": ["add", field(previous, "total"), ["if", valid, word, 0]],
            },
        ]
        step = [
            "if",
            field(item, "enabled"),
            ["let", ["call", NORM, field(item, "reading")], updated],
            value,
        ]
        program = ["fold", self.width, ["length", ARG], ["literal", state, start], step]
        yield MAIN, "function", fn([rows, I], state, program, True)
        yield SENTINEL, "function", function(["lshr", ARG, 1])
        yield NORM_SPEC, "contract", contract(NORM, ["eq", ["is_ok", RESULT], ["ge", ARG, 0]])
        count, alerts = (field(RESULT, key) for key in ("count", "alerts"))
        bounded = [
            "and",
            ["ge", alerts, 0],
            ["and", ["le", alerts, count], ["le", count, self.width]],
        ]
        yield MAIN_SPEC, "contract", contract(MAIN, bounded, [NORM_SPEC])
        yield PROOF, "proof", {"contract": MAIN_SPEC}
        fixture = {"input": {"hex": self.data}}
        yield (
            UNIT,
            "test",
            dict(
                subject=NORM,
                args=[-1],
                expected={"error": "bad"},
                **(fixture if self.reads else {}),
            ),
        )
        args = self.arguments(4)
        expected = self.oracle(args)
        expected["total"] = signed(expected["total"] + int(self.reject))
        yield (
            INTEGRATION,
            "test",
            dict(subject=MAIN, suite="integration", args=args, expected=expected, **fixture),
        )
        yield (
            PROPERTY,
            "test",
            dict(
                subject=MAIN,
                suite="property",
                cases=24,
                predicate=bounded,
                seed=self.seed,
                **fixture,
            ),
        )
        yield CONTROL, "test", {"subject": SENTINEL, "args": [-1], "expected": MAX}


def edits(p, turn, rng):
    changes = []
    for node, kind, payload in p.nodes():
        args = {"id": node, "payload": payload, "metadata": {"turn": turn}}
        if not turn:
            args["kind"] = kind
        changes.append({"op": "graph.mutate" if turn else "graph.create", "args": args})
    rng.shuffle(changes)
    return changes


def pad(call):
    # Cross the paged storage threshold with metadata nodes. Keep cold
    # compilation cost proportional to the three executable functions.
    tx = call("begin")["tx"]
    for first in range(0, 1024, 256):
        call(
            "batch",
            tx=tx,
            changes=[
                {
                    "op": "graph.create",
                    "args": {"id": uuid(100 + i), "kind": "constant", "payload": {"value": i}},
                }
                for i in range(first, first + 256)
            ],
        )
    call("commit", tx=tx)


def variants(rng, rounds):
    base = Program()
    yield base
    yield replace(base, subtract=True)
    yield replace(base, data="00ff")
    yield replace(base, seed=-1)
    yield replace(base, bias=MIN)
    yield base
    yield replace(base, extra=True)
    yield replace(base, reverse=True)
    yield replace(base, indirect=False)
    yield replace(base, reads=False)
    yield replace(base, reject=True)
    for _ in range(rounds):
        yield Program(
            width=rng.randint(1, 5),
            bias=rng.choice(LIMITS),
            indirect=rng.choice([True, False]),
            reverse=rng.choice([True, False]),
            reads=rng.choice([True, False]),
            extra=rng.choice([True, False]),
            subtract=rng.choice([True, False]),
            data=rng.randbytes(rng.randrange(6)).hex(),
            seed=rng.randint(-10, 10),
            reject=rng.randrange(6) == 0,
        )
    yield base


def candidates(old, new):
    # Independent knowledge of this program. Shared enum and effect changes
    # affect both sides of the call. A bias has no impact on the call ABI.
    if old is None:
        return {NORM, MAIN, SENTINEL}
    if (old.indirect, old.reverse, old.reads) != (new.indirect, new.reverse, new.reads):
        return {NORM, MAIN}
    result = set()
    if (old.width, old.extra) != (new.width, new.extra):
        result.add(MAIN)
    if (old.bias, old.subtract) != (new.bias, new.subtract):
        result.add(NORM)
    return result


def compare(cached, fresh, old, p, turn, changes, branch):
    tx, other = (client("begin", branch=branch)["tx"] for client in (cached, fresh))
    plan = cached("preview", tx=tx, changes=changes, limit=100)
    expected_work = candidates(old, p)
    units = {row["id"]: row["compile"] for row in plan["items"] if "compile" in row}
    assert units.keys() == expected_work, (units, expected_work, old, p)
    assert plan["impact"]["compile_candidates"] == len(expected_work)
    assert not plan["staged"] and plan["impact"]["cache_checked"]
    current = {key for key, unit in units.items() if unit["cache_status"] == "current"}
    a = cached("batch", tx=tx, changes=changes, if_review=plan["review"])
    b = fresh("batch", tx=other, changes=changes)
    assert a["snapshot"] == b["snapshot"] == plan["snapshot"] and a["changes"] == b["changes"]
    results = {}
    for operation, opts in (
        ("compile", {"verbose": True}),
        ("smt", {"id": MAIN_SPEC, "part": "violation"}),
        ("verify", {"verbose": True, "policy": "release", "error": p.reject}),
    ):
        warm, cold = [
            client(operation, tx=t, **opts) for client, t in ((cached, tx), (fresh, other))
        ]
        stats = warm.pop("stats")
        recomputed = cold.pop("stats")
        assert recomputed["query_executions"] and recomputed["query_reused"] == 0
        if operation == "compile":
            assert warm.pop("persisted") and not cold.pop("persisted")
            executed = set(stats["queries"]["compile"]["nodes"])
            assert executed <= expected_work - current, (executed, units, old, p)
            assert SENTINEL not in executed or turn == 0
        assert warm == cold, (operation, warm, cold)
        results[operation] = stats
    tests = results["verify"]["queries"]["run_test"]["nodes"]
    assert not turn or CONTROL not in tests
    if turn in (1, 4):
        assert results["compile"]["queries"]["compile"]["nodes"] == [NORM]
        assert results["verify"]["queries"]["verify_contract"]["nodes"] == [NORM_SPEC]
        assert results["smt"]["query_executions"] == 0
    if turn == 6:
        assert results["compile"]["queries"]["compile"]["nodes"] == [MAIN]
        assert set(tests) == {INTEGRATION, PROPERTY}
    if turn == 7:
        assert set(results["compile"]["queries"]["compile"]["nodes"]) == {NORM, MAIN}
        assert set(tests) == {UNIT, INTEGRATION, PROPERTY}
    if turn in (2, 3):
        assert results["compile"]["query_executions"] == 0
        assert results["verify"]["solver_checks"] == results["smt"]["query_executions"] == 0
        assert set(tests) == ({UNIT, INTEGRATION, PROPERTY} if turn == 2 else {PROPERTY})
    if turn and p == Program():
        assert all(r["query_executions"] == 0 for r in results.values())
    samples = [p.arguments(i) for i in range(28)]
    expected = [p.oracle(row) for row in samples]
    inputs = {"id": MAIN, "inputs": samples, "input": {"hex": p.data}}
    observed = cached("execute", tx=tx, **inputs)
    assert observed["stats"]["query_executions"] == 0
    assert observed["results"] == fresh("execute", tx=other, **inputs)["results"] == expected
    fresh("abort", tx=other)
    committed = cached("commit", tx=tx, error=p.reject)
    if p.reject:
        assert "committed" not in committed
        cached("abort", tx=tx)
    else:
        assert committed["stats"]["query_executions"] == 0
        assert fresh("history", branch=branch)["head"] == committed["committed"]
    return len(samples), len(expected_work), len(executed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mcp", type=Path)
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument("--seed", type=int, default=156091)
    parser.add_argument("--paged", action="store_true")
    parser.add_argument("--optimized", action="store_true")
    args = parser.parse_args()
    rng = random.Random(args.seed)
    options = ["--structured-only", "--allow-spec-changes"]
    if args.optimized:
        options.append("-O2")
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "history.sqlite"
        with (
            Client(args.mcp, db, *options, "--jobs", "4") as cached,
            Client(args.mcp, db, *options, "--no-cache") as fresh,
        ):
            if args.paged:
                pad(cached.call)
            programs = list(variants(rng, args.rounds))
            cases = predicted = compiled = 0
            heads = {"main": None}
            for turn, p in enumerate(programs):
                try:
                    if turn == 8:
                        cached.call("branch", name="alternate")
                        heads["alternate"] = heads["main"]
                    branch = "alternate" if turn >= 8 and turn % 2 == 0 else "main"
                    observed = compare(
                        cached.call, fresh.call, heads[branch], p, turn, edits(p, turn, rng), branch
                    )
                    cases += observed[0]
                    predicted += observed[1]
                    compiled += observed[2]
                    if not p.reject:
                        heads[branch] = p
                except Exception:
                    print(f"seed {args.seed} turn {turn}: {p}", file=sys.stderr)
                    raise
    print(
        json.dumps(
            {
                "seed": args.seed,
                "drafts": len(programs),
                "rejected": sum(p.reject for p in programs),
                "paged": args.paged,
                "optimized": args.optimized,
                "oracle_cases": cases,
                "compile_candidates": predicted,
                "objects_compiled": compiled,
            }
        )
    )


if __name__ == "__main__":
    main()
