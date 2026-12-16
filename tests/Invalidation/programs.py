"""Compare cached parallel work with serial fresh work on identical MCP drafts."""
import argparse
from dataclasses import dataclass, replace
import json
from pathlib import Path
import random
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client, ARG, RESULT, function, contract

LEFT, RIGHT, ROOT, LC, RC, TOP, PROOF, UNIT, PROP, INTEGRATION = (
    f"be000000-0000-4000-8000-{i:012x}" for i in range(10))
SAMPLES = [-(1 << 63), -1, 0, 1, (1 << 63) - 1]


def wrap(n):
    return (n + (1 << 63)) % (1 << 64) - (1 << 63)


def adds(amount):
    return ["eq", RESULT, ["add", ARG, amount]]


@dataclass(frozen=True)
class Program:
    left: int = 1
    right: int = -1
    alternate: bool = False
    bias: int = 1
    rewrite: bool = False
    domain: bool = False
    seed: int = 0
    fault: str = ""

    def delta(self):
        return (self.right if self.alternate else self.left) + self.bias

    def edits(self, turn, rng):
        call, assumption = (RIGHT, RC) if self.alternate else (LEFT, LC)
        body = ["sub", ARG, -self.left] if self.rewrite else ["add", ARG, self.left]
        post = adds(self.left + (self.fault == "contract"))
        pre = ["eq", ARG, ARG] if self.domain else True
        nodes = [
            (LEFT, "function", function(body)),
            (RIGHT, "function", function(["add", ARG, self.right])),
            (ROOT, "function", function(["add", ["call", call, ARG], self.bias])),
            (LC, "contract", contract(LEFT, post, pre=pre)),
            (RC, "contract", contract(RIGHT, adds(self.right))),
            (TOP, "contract", contract(ROOT, adds(self.delta()), [assumption])),
            (PROOF, "proof", {"contract": TOP}),
            (UNIT, "test", {"subject": LEFT, "args": [41], "expected": 41 + self.left}),
            (PROP, "test", {"subject": RIGHT, "suite": "property", "cases": 24,
                            "seed": self.seed, "predicate": adds(self.right)}),
            (INTEGRATION, "test", {"subject": ROOT, "suite": "integration", "args": [40],
                                   "expected": 40 + self.delta() + (self.fault == "test")}),
        ]
        rng.shuffle(nodes)
        for uuid, kind, payload in nodes:
            args = {"id": uuid, "payload": payload, "metadata": {"turn": turn}}
            if turn == 0:
                args["kind"] = kind
            yield {"op": "graph.mutate" if turn else "graph.create", "args": args}


def sequence(rng, rounds):
    base = Program()
    yield base
    yield replace(base, rewrite=True)
    yield replace(base, domain=True)
    yield replace(base, fault="test")
    yield replace(base, fault="contract")
    yield replace(base, alternate=True, seed=3)
    for i in range(rounds):
        yield Program(rng.randint(-12, 12), rng.randint(-12, 12), bool(rng.getrandbits(1)),
                      rng.randint(-8, 8), bool(rng.getrandbits(1)), bool(rng.getrandbits(1)),
                      rng.randrange(20), rng.choice(["", "", "", "test", "contract"]))
    yield base


def compare(cached, fresh, program, changes, known):
    base, reference = cached("begin"), fresh("begin")
    tx, other = base["tx"], reference["tx"]
    assert base["base"] == reference["base"]
    staged = cached("batch", tx=tx, changes=changes)
    check = fresh("batch", tx=other, changes=changes)
    assert staged["snapshot"] == check["snapshot"] and staged["changes"] == check["changes"]
    results = {}
    for operation in ("compile", "verify"):
        options = {"policy": "release", "verbose": True} if operation == "verify" else {}
        incremental = cached(operation, tx=tx, error=bool(options and program.fault), **options)
        independent = fresh(operation, tx=other, error=bool(options and program.fault), **options)
        cold = independent.pop("stats")
        stats = incremental.pop("stats")
        assert cold["query_reused"] == cold["memory_hits"] == 0 and cold["query_executions"]
        if staged["snapshot"] in known:
            assert staged["staging_stats"]["query_executions"] == stats["query_executions"] == 0
        if operation == "compile":
            assert incremental.pop("persisted") and not independent.pop("persisted")
            assert len(incremental["items"]) == 3
        assert incremental == independent, (program, incremental, independent)
        results[operation] = incremental
    assert results["verify"]["ok"] == (not program.fault)
    assert results["verify"]["obligations"] == (7 if program.fault else 10)
    run = cached("execute", tx=tx, id=ROOT, inputs=[[x] for x in SAMPLES])
    assert run["results"] == [wrap(x + program.delta()) for x in SAMPLES]
    assert run["stats"]["query_executions"] == 0
    fresh("abort", tx=other)
    outcome = cached("commit", tx=tx, error=bool(program.fault))
    if program.fault:
        assert not outcome["ok"] and "committed" not in outcome
        cached("abort", tx=tx)
        assert fresh("history")["head"] == base["base"]
    else:
        assert outcome["ok"] and outcome["stats"]["query_executions"] == 0
        assert fresh("history")["head"] == outcome["committed"]
        known.add(staged["snapshot"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mcp", type=Path)
    parser.add_argument("--seed", type=int, default=59131)
    parser.add_argument("--rounds", type=int, default=3)
    args = parser.parse_args()
    rng = random.Random(args.seed)
    known = set()
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "programs.sqlite"
        options = ["--allow-spec-changes", "--policy", "critical", "--structured-only"]
        with (Client(args.mcp, db, *options, "--jobs", "4") as cached,
              Client(args.mcp, db, *options, "--no-cache") as fresh):
            programs = list(sequence(rng, args.rounds))
            for turn, program in enumerate(programs):
                try:
                    compare(cached.call, fresh.call, program, list(program.edits(turn, rng)), known)
                except Exception:
                    print(f"seed {args.seed}, turn {turn}, {program}", file=sys.stderr)
                    raise
    print(json.dumps({"seed": args.seed, "programs": len(programs),
                      "rejected": sum(bool(p.fault) for p in programs),
                      "unique_successes": len(known)}))


if __name__ == "__main__":
    main()
