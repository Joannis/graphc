"""Compare randomized expression merges with an independent evaluator and a fresh worker."""

import argparse
import random
import sys
import tempfile
from copy import deepcopy
from pathlib import Path
from uuid import NAMESPACE_URL, uuid5

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import ARG, Client, function

CASES = [-5, 0, 1, 7, 1 << 62, -(1 << 63)]


def generate(rng, depth=3, scope=0):
    if depth == 0:
        if scope and rng.randrange(3) == 0:
            return ["local", rng.randrange(scope)]
        return ARG if rng.randrange(2) else rng.randint(-3, 3)
    op = rng.choice(["let", "fold", "if", "add", "sub", "mul", "bit_xor"])
    # Guarantee several editable literals, including repeated values.
    left = rng.randint(-3, 3) if depth == 1 else generate(rng, depth - 1, scope)
    right = generate(rng, depth - 1, scope + {"let": 1, "fold": 2}.get(op, 0))
    if op == "fold":
        return [op, 2, 2, left, right]
    if op == "if":
        return [op, ["lt", ARG, 3], left, right]
    return [op, left, right]


def evaluate(expr, x, scope=()):
    if isinstance(expr, int):
        return expr
    op = expr[0]
    if op == "arg":
        return x
    if op == "local":
        return scope[expr[1]]
    if op == "fold":
        # All generated folds have constant trip count two.
        state = evaluate(expr[3], x, scope)
        for i in range(2):
            state = evaluate(expr[4], x, (state, i, *scope))
        return state
    left = evaluate(expr[1], x, scope)
    if op == "let":
        return evaluate(expr[2], x, (left, *scope))
    if op == "if":
        return evaluate(expr[2 if left else 3], x, scope)
    right = evaluate(expr[2], x, scope)
    if op == "lt":
        return left < right
    value = {
        "add": left + right,
        "sub": left - right,
        "mul": left * right,
        "bit_xor": left ^ right,
    }[op]
    return (value + (1 << 63)) % (1 << 64) - (1 << 63)


def plan(rng, body, rows):
    fixed = {row["path"] + "/2" for row in rows if row["operation"] == "fold"}
    sites = [row for row in rows if row["operation"] == "integer" and row["path"] not in fixed]
    expected = deepcopy(body)
    edits = [[], []]
    untouched = {row["path"]: row["expression_id"] for row in rows}
    for i, site in enumerate(rng.sample(sites, rng.randint(2, len(sites)))):
        selector = rng.choice(["path", "expression_id"])
        replacement = rng.choice([rng.randint(4, 8), ["sub", ARG, 4], ["mul", 5, ARG]])
        edits[i % 2].append({selector: site[selector], "body": replacement})
        # Apply the disjoint edits directly to the original Python tree.
        path = site["path"]
        del untouched[path]
        indices = [int(token) for token in path.split("/")[1:]]
        parent = expected
        for index in indices[:-1]:
            parent = parent[index]
        parent[indices[-1]] = replacement
    return edits, expected, untouched


def compare(cached, fresh, seed):
    rng = random.Random(seed)
    body = generate(rng)
    subject = uuid5(NAMESPACE_URL, f"urn:graphc:merge:{seed}")
    node = str(subject)
    test = str(uuid5(subject, "fuzz"))
    tx = cached("begin")["tx"]
    initial = cached("create", tx=tx, id=node, kind="function", payload=function(body))
    cached("add_test", tx=tx, id=test, subject=node, suite="fuzz", seed=1, cases=8)
    cached("commit", tx=tx)
    rows = cached("expressions", id=node, limit=100)["items"]
    (source, target), expected, untouched = plan(rng, body, rows)

    def stage(call, branch, edits):
        token = call("begin", branch=branch)["tx"]
        call("mutate", tx=token, id=node, if_revision=initial["revision"], edits=edits)
        return token

    # Reverse both the merge direction and the edit order in the fresh run.
    # Each side edits disjoint occurrences, so even newly assigned IDs must agree.
    branch, reverse = "side-" + node, "reverse-" + node
    cached("branch", name=branch)
    cached("branch", name=reverse)
    first = cached("commit", tx=stage(cached, branch, source))["committed"]
    second = cached("commit", tx=stage(cached, reverse, target[::-1]))["committed"]
    left = stage(cached, "main", target)
    right = stage(fresh, "main", source[::-1])
    for call, token, name, commit in (
        (cached, left, branch, first),
        (fresh, right, reverse, second),
    ):
        assert call("merge", tx=token, source=name, if_source=commit)["staged"] == 1
        assert call("query", id=node, tx=token, fields=["body"])["body"] == expected

    assert cached("diff", id=node, tx=left, limit=100) == fresh(
        "diff", id=node, tx=right, limit=100
    )
    merged = cached("expressions", id=node, tx=left, limit=100)["items"]
    assert merged == fresh("expressions", id=node, tx=right, limit=100)["items"]
    assert len({row["expression_id"] for row in merged}) == len(merged)
    assert untouched.items() <= {row["path"]: row["expression_id"] for row in merged}.items()
    cached("verify", tx=left, id=node)
    for operation, options in [
        ("compile", {}),
        ("verify", {"verbose": True}),
        ("execute", {"inputs": [[x] for x in CASES]}),
    ]:
        warm = cached(operation, tx=left, id=node, **options)
        cold = fresh(operation, tx=right, id=node, **options)
        assert warm.pop("stats")["query_executions"] == 0
        stats = cold.pop("stats")
        assert stats["query_reused"] == 0 and stats["query_executions"] > 0
        if operation == "compile":
            assert warm.pop("persisted") and not cold.pop("persisted")
        if operation == "execute":
            assert warm["results"] == [evaluate(expected, x) for x in CASES]
        assert warm == cold, (warm, cold)
    fresh("abort", tx=right)
    cached("commit", tx=left)
    assert fresh("expressions", id=node, limit=100)["items"] == merged


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--seed", type=int, default=926415)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    server = args.bin / "graph-mcp"
    # Bound history size and requests per session during extended runs.
    for start in range(0, args.rounds, 8):
        with tempfile.TemporaryDirectory() as work:
            db = Path(work) / "differential.sqlite"
            with (
                Client(server, db, "--jobs", "4") as cached,
                Client(server, db, "--no-cache") as fresh,
            ):
                for i in range(start, min(start + 8, args.rounds)):
                    try:
                        compare(cached.call, fresh.call, args.seed + i)
                    except Exception:
                        print(f"Reproduce with --seed {args.seed + i} --rounds 1", file=sys.stderr)
                        raise
    print(f"{args.rounds} merges, {args.rounds * len(CASES)} oracle cases")


if __name__ == "__main__":
    main()
