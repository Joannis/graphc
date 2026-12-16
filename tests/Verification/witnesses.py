"""Compare concrete Z3 witnesses with finite sets of failures ordered by input bits."""
import argparse
import json
from pathlib import Path
import random
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client, contract


MASK = 2**64 - 1
INTEGERS = [0, 1, 2, 17, -1, -2, -(2**63), -(2**63) + 1, 2**63 - 1]


def combine(op, terms):
    if not terms:
        return op == "and"
    if len(terms) == 1:
        return terms[0]
    mid = len(terms) // 2
    return [op, combine(op, terms[:mid]), combine(op, terms[mid:])]


def fixture(seed):
    rng = random.Random(seed)

    def sample(ty):
        if ty == "bool":
            return bool(rng.getrandbits(1))
        if rng.randrange(2):
            return rng.choice(INTEGERS)
        return rng.randrange(-(2**63), 2**63)

    changes, expected = [], {}
    for index in range(36):
        arity = index % 9
        types = ["i64" if index < 9 or rng.randrange(3) else "bool" for _ in range(arity)]
        candidates = [[sample(ty) for ty in types] for _ in range(7)]
        # Keep a nonempty prefix constant in some sets so the first decision
        # can occur several hundred bits into a concatenated argument tuple.
        prefix = rng.randrange(arity) if arity else 0
        for row in candidates[1:]:
            row[:prefix] = candidates[0][:prefix]
        chosen = min(candidates, key=lambda row: tuple(v & MASK for v in row))
        failure = combine("or", [combine("and", [["eq", ["arg", i], v]
                                                 for i, v in enumerate(row)])
                                 for row in candidates])
        subject = f"53000000-0000-4000-8000-{index:012d}"
        obligation = f"54000000-0000-4000-8000-{index:012d}"
        expected[obligation] = chosen
        for ident, kind, payload in [
                (subject, "function", {"interface": {"params": types, "result": "i64"},
                                       "effects": [], "body": 0}),
                (obligation, "contract", contract(subject, ["not", failure]))]:
            changes.append({"op": "graph.create",
                            "args": {"id": ident, "kind": kind, "payload": payload}})
    return changes, expected


def run(cli, seed):
    changes, expected = fixture(seed)
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "witness.sqlite"
        records = None
        for mode, flags in [("cold", []), ("warm", []), ("fresh", ["--no-cache"])]:
            with Client(cli, db, "--policy", "critical", "--structured-only", *flags) as client:
                tx = client.call("begin")["tx"]
                client.call("batch", tx=tx, changes=changes)
                report = client.call("verify", tx=tx, verbose=True, limit=100, error=True)
                assert not report["ok"] and not report["diagnostics"], report.get("diagnostics")
                observed = {e["obligation"]: e for e in report["results"]}
                assert observed.keys() == expected.keys()
                for ident, row in expected.items():
                    entry = observed[ident]
                    assert entry["status"] == "disproven" and entry["reusable"], entry
                    example = entry["details"]["counterexample"]
                    assert example["canonical"] and not example["abstract"]
                    assert json.dumps(example["args"]) == json.dumps(row), (row, example)
                assert (report["stats"]["query_executions"] == 0) == (mode == "warm")
                if mode == "fresh":
                    assert report["stats"]["query_reused"] == 0
                if records is not None:
                    assert records == observed
                records = observed
    return {"seed": seed, "contracts": len(records),
            "evidence": [records[k]["evidence"] for k in sorted(records)]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mcp", type=Path)
    parser.add_argument("--seed", type=int, default=71)
    args = parser.parse_args()
    print(json.dumps(run(args.mcp, args.seed)))
