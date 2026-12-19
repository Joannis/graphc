"""Induction on actual recursive bodies, checked calls, worker and portable proofs."""
import argparse
from pathlib import Path
import tempfile

from certificates import claim, out
from flow import a, b, create
from service import Client, run
from specializations import stage
from variants import leaf, pair, tree


def main(tools, root):
    db = root / "induction.sqlite"
    mcp, cli, checker = (tools / k for k in ("graph-mcp", "graphc", "graph-proof"))
    flags = ["--allow-spec-changes", "--solver-ms", "12000", "--solver-rlimit", "30000000"]
    t = dict(tree, capacity=5)
    size = ["node_count", a]
    left, right = (["case_field", a, "pair", k] for k in ("left", "right"))
    law = ["eq", out, size]
    example = pair(leaf(-9), pair(leaf(2), leaf(7)))

    def count(fn, x, y):
        return ["if", ["is_case", a, "leaf"], 1,
                ["add", 1, ["add", ["call", fn, x], ["call", fn, y]]]]

    with Client(mcp, db, *flags) as agent:
        call = agent.call
        ids = stage(call, [
            create("count", [t], "i64", count("$count", left, right), effects=[]),
            claim("length", "count", law),
            create("consumer", [t], "i64", ["call", "$count", a], effects=[]),
            claim("consumerLaw", "consumer", law, assumes=["length"]),
            create("direct", [t], "i64", size, effects=[]),
            claim("directLaw", "direct", law),
            create("accumulate", ["i64", t], "i64", ["if", ["is_case", b, "leaf"],
                   ["add", a, 1], ["call", "$accumulate", ["add", 1, ["call", "$accumulate",
                    a, ["case_field", b, "pair", "left"]]], ["case_field", b, "pair", "right"]]],
                   effects=[]),
            claim("accumulated", "accumulate", ["eq", out, ["add", a, ["node_count", b]]]),
        ])
        tx = call("begin")["tx"]
        call("add_test", tx=tx, subject=ids["count"], suite="property", cases=40,
             seed=15, predicate=law)
        call("commit", tx=tx)

        def contracts(report):
            return {v["obligation"]: v for v in report["results"] if v["kind"] == "contract"}

        warm = call("verify", verbose=True)
        proofs = contracts(warm)
        assert not warm["stats"]["query_executions"]
        for name, pos in [("length", 0), ("accumulated", 1)]:
            proof = proofs[ids[name]]
            assert proof["status"] == "proven"
            assert proof["details"]["depth_bound"] == 5
            assert proof["details"]["induction"] == {"parameter": pos, "measure": "node_count"}
        assert proofs[ids["consumerLaw"]]["details"]["depth_bound"] == 6
        for name in ("count", "consumer", "direct"):
            assert call("execute", id=ids[name], args=[example])["result"] == 5
        assert call("execute", id=ids["accumulate"], args=[37, example])["result"] == 42
        assert call("validate_translation", id=ids["direct"])["status"] == "proven"
        smt = call("smt", id=ids["length"])
        assert smt["violation"]["required"] == "unsat"
        assert smt["induction"] == {"measure":"node_count","parameter":0,"capacity":5}
        cert = call("certificate", id=ids["length"])
        assert cert["status"] == "proven", cert
        assert call("certificate", id=ids["consumerLaw"])["status"] == "proven"
        call("preview", changes=[create("bad", ["i64"], "i64", size, effects=[])], error=True)
        for body, reason in [(["call", ids["count"], a], "structural_descent"),
                             (count(ids["count"], left, left), "postcondition")]:
            tx = call("begin")["tx"]
            call("mutate", tx=tx, id=ids["count"], body=body)
            report = call("verify", tx=tx, id=ids["length"], verbose=True, error=True)
            failed = contracts(report)[ids["length"]]
            assert failed["status"] == "unknown" and not failed["reusable"], failed
            witness = failed["details"]["counterexample"]
            assert witness["abstract"] and witness["reason"] == reason, failed
            assert call("certificate", tx=tx, id=ids["length"])["status"] != "proven"
            call("abort", tx=tx)

        tx = call("begin")["tx"]
        restriction = {"subject":ids["count"],"contract":{"assumptions":[],
                       "requires":["is_case",a,"pair"],"ensures":law}}
        call("mutate", tx=tx, id=ids["length"], payload=restriction)
        failed = contracts(call("verify", tx=tx, id=ids["length"], verbose=True, error=True))
        assert failed[ids["length"]]["details"]["counterexample"]["reason"] == "callee_precondition"
        call("abort", tx=tx)
        # Reordering recursive calls needs a new implementation proof but
        # reestablishes the same theorem and depth bound for the consumer.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["count"], body=count(ids["count"], right, left))
        report = call("verify", tx=tx, verbose=True)
        changed = contracts(report)
        assert changed[ids["length"]]["key"] != proofs[ids["length"]]["key"]
        assert changed[ids["consumerLaw"]] == proofs[ids["consumerLaw"]]
        assert report["stats"]["queries"]["verify_contract"]["nodes"] == [ids["length"]]
        call("commit", tx=tx)
        revised = call("certificate", id=ids["length"])
        assert revised["status"] == "proven" and revised["theorem"] != cert["theorem"]
        assert not call("verify")["stats"]["query_executions"]
    scripts = run(root, cli, "smt", db, root / "formulas", "--root", ids["consumerLaw"])
    assert scripts["depth_bound"] == 6 and scripts["contracts"] == 2
    file = root / "size.json"
    written = run(root, cli, "certificate", db, ids["length"], file, *flags[1:])
    assert written["digest"] == revised["digest"]
    assert run(root, checker, file, "--expect", revised["theorem"])["status"] == "proven"
    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("verify", verbose=True)
        assert contracts(fresh) == changed and not fresh["stats"]["query_reused"]
        assert fresh["stats"]["solver_checks"] and fresh["stats"]["test_executions"]
        assert agent.call("certificate", id=ids["length"])["digest"] == revised["digest"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
