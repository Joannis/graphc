"""Independently check bounded recursive values and proof reuse after edits."""
import argparse
from copy import deepcopy
from pathlib import Path
import tempfile

from certificates import claim
from flow import a, create
from service import Client, run
from specializations import stage
from variants import leaf, pair, payload, select, tree


def swap(name, shape):
    n, left, right = map(payload, ("n", "left", "right"))
    body = select({"leaf": ["variant", shape, "leaf", {"n": n}],
                   "pair": ["variant", shape, "pair", {"left": right, "right": left}]})
    # Project the first child of the new root and the second child of the original.
    # Their complete canonical subtrees must agree, including internal nodes.
    post = ["if", ["is_case", a, "pair"],
            ["eq", ["case_field", ["result"], "pair", "left"], ["case_field", a, "pair", "right"]],
            ["eq", ["result"], a]]
    return [create(name, [shape], shape, body), claim(name + "Law", name, post)]


def main(tools, root):
    db = root / "trees.sqlite"
    detached = root / "detached"
    detached.mkdir()
    flags = ["--solver-rlimit", "30000000", "--solver-ms", "20000"]
    mcp, cli, checker = (tools / k for k in ("graph-mcp", "graphc", "graph-proof"))
    small = dict(tree, capacity=5, variant={**tree["variant"], "leaf": {"n": "bool"}})
    # More than 32 shapes. Exercise the symbolic addressing path as well.
    many = {"capacity": 5, "variant": {"a": {}, "b": {}, "c": {"child": "self"},
                                      "d": {"left": "self", "right": "self"}}}
    keep = ["if", ["is_case", a, "c"],
            ["variant", many, "c", {"child": ["case_field", a, "c", "child"]}], a]
    too_wide = dict(tree, capacity=8)
    with Client(mcp, db, "--allow-spec-changes", *flags) as agent:
        call = agent.call
        ids = stage(call, [
            *swap("flip", small), *swap("large", tree),
            create("keep", [many], many, keep, effects=[]),
            claim("identity", "keep", ["eq", ["result"], a]),
            create("wide", [too_wide], too_wide, a, effects=[]),
            claim("tooLarge", "wide", ["eq", ["result"], a]),
        ])
        subject = ids["flipLaw"]
        issued = call("certificate", id=subject, request={"mode": "export"})
        assert issued["status"] == "proven" and issued["rules"] > 0
        doc = issued["certificate"]
        checked = call("check_certificate", id=subject, request={"certificate": doc})
        assert checked["status"] == "proven" and not checked["stats"]["solver_checks"]
        assert call("certificate", id=ids["identity"])["status"] == "proven"
        rejected = call("certificate", id=ids["tooLarge"])
        assert rejected["status"] == "unsupported" and "512" in rejected["reason"]
        # A re-pinned implementation that keeps both children in place violates
        # the law, even with well-formed constructors and valid payloads.
        tx = call("begin")["tx"]
        call("mutate", id=ids["flip"], body=a, tx=tx)
        forged = deepcopy(doc)
        forged["theorem"]["functions"][ids["flip"]]["body"] = a
        verdict = call("check_certificate", tx=tx, id=subject, request={"certificate": forged})
        assert verdict["status"] == "rejected" and verdict["reason"] != "theorem pin mismatch"
        assert not verdict["stats"]["solver_checks"]
        assert call("certificate", id=subject, tx=tx)["status"] == "disproven"
        call("abort", tx=tx)
        warm = call("certificate", id=subject, request={"mode": "export"})
        assert not warm["stats"]["query_executions"] and warm["artifact"] == issued["artifact"]
        big = ids["largeLaw"]
        proof = call("certificate", id=big)
        assert proof["status"] == "proven", proof
        sample = pair(pair(leaf(1), leaf(2)), pair(leaf(-4), leaf(7)))
        output = call("execute", id=ids["large"], args=[sample])["result"]
        assert output == pair(sample["pair"]["right"], sample["pair"]["left"])

    target = detached / "swap.json"
    run(root, cli, "certificate", db, big, target, "--solver-rlimit", "0", error="options")
    assert not target.exists()
    written = run(root, cli, "certificate", db, big, target, *flags)
    assert written["digest"] == proof["digest"] and not written["stats"]["solver_checks"]
    verified = run(detached, checker, target.name, "--expect", proof["theorem"])
    assert verified["status"] == "proven" and verified["digest"] == proof["digest"]
    assert verified["rules"] == proof["rules"]
    print("tree rules", verified["rules"], "bytes", written["bytes"])
    with Client(mcp, db, "--no-cache", *flags) as agent:
        checked = agent.call("check_certificate", id=subject, request={"certificate": doc})
        assert checked["digest"] == issued["digest"] and not checked["stats"]["solver_checks"]
        fresh = agent.call("certificate", id=big)
        assert fresh["artifact"] == proof["artifact"] and not fresh["stats"]["query_reused"]
        assert fresh["stats"]["solver_checks"] > 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
