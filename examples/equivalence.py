#!/usr/bin/env python3
"""Find the first overflow in a tempting rewrite and prove a safe replacement."""

import argparse
import tempfile
from pathlib import Path

from agent import ARG, Client, function


def run(binary, db):
    original = ["div", ["mul", ARG, 2], 2]
    with Client(binary, db) as session:
        call = session.call
        tx = call("begin")["tx"]
        subject = call(
            "create", tx=tx, kind="function", name="round_trip", payload=function(original)
        )["id"]
        identity = call("create", tx=tx, kind="function", name="identity", payload=function(ARG))[
            "id"
        ]
        caller = call(
            "create",
            tx=tx,
            kind="function",
            name="client",
            payload=function(["call", subject, ARG]),
        )["id"]
        call("add_test", tx=tx, subject=subject, args=[21], expected=21)
        base = call("commit", tx=tx)["committed"]

        def step(replacement):
            return {
                "action": "replace",
                "id": subject,
                "pattern": original,
                "replacement": replacement,
                "expect": 1,
            }

        # Multiplication wraps before signed division. The example alone misses this.
        tempting = step(ARG)
        assert call("refactor", steps=[tempting])["verified"]
        rejected = call("refactor", steps=[tempting], equivalence=True, error=True)
        proof = rejected["equivalence"]["failure"]
        assert proof["status"] == "disproven" and "review" not in rejected
        example = proof["details"]["counterexample"]
        assert example["args"] == [2**62] and example["canonical"]
        for fn, side in ((subject, "left"), (identity, "right")):
            observed = call("execute", id=fn, args=example["args"])["result"]
            assert observed == example[side]["result"]
        print(
            "The test passed. At",
            example["args"][0],
            "the original returned",
            example["left"]["result"],
            "and the rewrite returned",
            example["right"]["result"],
        )

        domain = ["and", ["ge", ARG, -(2**62)], ["lt", ARG, 2**62]]
        limited = call("equivalence", id=subject, target=identity, requires=domain)
        assert limited["status"] == "proven"
        print("The identity rewrite is valid when doubling fits in i64.")

        # The wrapped product is always even, so an arithmetic shift divides it exactly.
        safe = step(["ashr", ["shl", ARG, 1], 1])
        preview = call("refactor", steps=[safe], equivalence=True, if_base=base)
        assert preview["verified"] and preview["equivalence"]["status"] == "proven"
        assert {item["id"] for item in preview["equivalence"]["items"]} == {subject, caller}
        tx = call("begin")["tx"]
        staged = call("stage_review", tx=tx, review=preview["review"])
        assert staged["staged"] and staged["equivalence"]["stats"]["solver_checks"] == 0
        published = call("commit", tx=tx)
        assert published["snapshot"] == preview["snapshot"]
        assert call("equivalence", id=caller, **{"from": base})["status"] == "proven"
        print("Proved the shift rewrite for all i64 inputs and committed the reviewed change.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(options.bin / "graph-mcp", Path(work) / "equivalence.sqlite")
