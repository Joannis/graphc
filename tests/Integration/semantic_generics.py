"""Exercise parametric proofs, typed instances and portable selection through MCP."""

import argparse
import json
import platform
import random
import sys
import tempfile
from pathlib import Path

from verified_composition import EXAMPLES, FLAGS, Client, compose, install, stage

sys.path.insert(0, str(EXAMPLES / "stdlib"))
from interval import interval


def discover(client):
    page = client.call("stdlib.get_generics", limit=3)
    assert page["total"] == 7
    rows = page["items"] + client.call("stdlib.get_generics", offset=3)["items"]
    assert len({r["id"] for r in rows}) == 7 and all(r["status"] == "proven" for r in rows)
    assert len(client.call("stdlib.get_generics", capability="collection.sort")["items"]) == 2
    table = {r["key"]: r for r in rows}
    selector = table["collection.get_or"]
    assert selector["parameters"]["N"] == {"min": 1, "max": 60}
    assert selector["proof"]["derivation"]["method"] == "value_embedding"
    assert client.call("stdlib.get_generics", generic=selector["id"])["items"] == [selector]
    for t, n in [("i16", 1), ("bool", 60), ({"record": {"ok": "bool", "id": "i32"}}, 4)]:
        elem = {"array": t, "length": n}
        req = {"params": [elem, "i64", t], "output": t, "effects": [], "evidence": ["formal_proof"]}
        found = client.call("stdlib.find", request=req, verbose=True)
        assert found["total"] == 1, found
        row = found["items"][0]
        assert row["key"] == "collection.get_or"
        assert found["prospective_subjects"] == [row["subject"]]
        assert row["instance"]["bindings"] == {"T": t, "N": n}
        assert row["checks"]["contract"]["theorem"] == selector["proof"]["artifact"]
        assert row["checks"]["contract"]["derivation"] == selector["proof"]["derivation"]
        # The projection and ordinary typed contract still have their own trace.
        assert found["stats"]["queries"]["generic_theorem"]["reused"] == 1
        assert found["stats"]["solver_checks"] == 0
        assert not client.call("stdlib.find", id=row["id"])["total"]
        assert client.call("stdlib.select_implementation", **req)["selected"]["id"] == row["id"]
        assert not client.call("stdlib.find_missing_capabilities", **req)["missing_direct_match"]
        if n == 4:
            xs = [{"ok": i % 2 == 0, "id": i} for i in range(n)]
            fallback = {"ok": False, "id": -1}
            plan = client.call(
                "stdlib.specialize",
                request={
                    "generic": selector["id"],
                    "bindings": row["instance"]["bindings"],
                    "evidence": ["formal_proof", "unit"],
                    "test": {"args": [xs, 2, fallback], "expected": xs[2]},
                },
            )
            tx = stage(client, plan)
            cases = [[xs, i, fallback] for i in [-1, 0, 3, 4, 2**63 - 1]]
            result = client.call("execute", tx=tx, id=plan["entry"], inputs=cases)
            assert result["results"] == [fallback, xs[0], xs[3], fallback, fallback]
            client.call("abort", tx=tx)
    return table


def reject(client, table):
    for key, bindings in [
        ("math.min", {"T": "f64"}),
        ("math.min", {"T": "bool"}),
        ("math.min", {"T": {"vector": "i64"}}),
        ("collection.get_or", {"T": "bool", "N": 0}),
        ("collection.get_or", {"T": "bool", "N": 61}),
        ("collection.get_or", {"T": "f64", "N": 2}),
        ("collection.get_or", {"T": {"record": {"f": "f32"}}, "N": 2}),
        ("collection.get_or", {"T": {"array": "i8", "length": 2}, "N": 60}),
        ("collection.get_or", {"T": "i8"}),
    ]:
        invalid = {"generic": table[key]["id"], "bindings": bindings}
        denied = client.call("stdlib.specialize", request=invalid)
        assert denied["status"] != "compatible" and not denied["changes"], invalid
        assert denied["excluded_generics"][0]["generic"] == invalid["generic"]
    assert client.call("stdlib.find", error=True, bindings={"T": "bool"})["error"] == "field"
    refused = client.call(
        "stdlib.find", generic=table["math.min"]["id"], params=["i8", "u8"], output="u8"
    )
    assert not refused["total"]
    illegal = interval()
    illegal["steps"][-1]["args"] = [["arg", 2], ["step", 1], ["step", 0]]
    bad = compose(client, illegal)
    assert bad["status"] != "compatible" and not bad["changes"]


def ordering(client):
    theorem = None
    tested = 0
    for t, low, high in [("i8", -128, 127), ("u8", 0, 255), ("u64", 0, 2**64 - 1)]:
        triple = {"array": t, "length": 3}
        req = {
            "input": triple,
            "output": triple,
            "properties": ["sorted", "permutation", "stable"],
            "constraints": {"allocations": 0},
            "effects": "pure",
            "evidence": ["formal_proof", "unit"],
            "test": {"args": [[high, low, high]], "expected": [low, high, high]},
        }
        plan = compose(client, req)
        assert plan["strategy"] == "instantiate" and not plan["obligations"], plan
        assert len(plan["instantiations"]) == 1
        assert len([c for c in plan["changes"] if c["args"]["kind"] == "function"]) == 2
        step = plan["steps"][0]
        assert step["instance"]["bindings"] == {"T": t}
        proof = step["checks"]["contract"]
        assert proof["derivation"]["method"] == "order_embedding"
        if theorem is None:
            theorem = proof["theorem"]
        assert proof["theorem"] == theorem
        tx = stage(client, plan)
        values = [low, high, 1, high // 2, high // 2 + 1]
        rows = [[[a, b, c]] for a in values for b in values for c in values]
        result = client.call("execute", tx=tx, id=plan["entry"], inputs=rows)
        assert result["results"] == [sorted(row[0]) for row in rows]
        tested += len(rows)
        client.call("abort", tx=tx)
    return tested


def induction(client, family):
    find = {
        "generic": family["id"],
        "bindings": {"T": "i16"},
        "effects": ["memory.read"],
        "evidence": ["formal_proof", "unit"],
    }
    result = client.call("stdlib.find", request=find, verbose=True)
    instance = result["items"][0]
    assert instance["checks"]["contract"]["theorem"] == family["proof"]["artifact"]
    assert result["stats"]["solver_checks"] == 0
    step = {"generic": family["id"], "args": [["arg", 0], ["arg", 1]]}
    request = {
        "params": [{"vector": "i16"}, "i16"],
        "output": "i64",
        "effects": ["memory.read"],
        "steps": [
            step,
            step,
            {"capability": "math.checked_sub", "args": [["step", 0], ["step", 1]]},
        ],
        "ensures": ["eq", ["result"], 0],
        "test": {"args": [[-5, 0, -6], -4], "expected": 0},
    }
    plan = compose(client, request)
    assert len(plan["instantiations"]) == 1 and plan["steps"][0] == plan["steps"][1]
    assert plan["steps"][0]["id"] == instance["id"]
    tx = stage(client, plan)
    actual = client.call(
        "execute",
        tx=tx,
        id=instance["subject"],
        inputs=[[[300] * 2000 + [-7, -9], -1], [[], -1], [[-1, 1], -1]],
    )
    assert actual["results"] == [2000, 0, 2]
    client.call("abort", tx=tx)


# Cross-compilation can establish object availability. It supplies no worker observations.
def foreign_instances(client):
    triple = (
        "aarch64-unknown-linux-gnu"
        if platform.machine().lower() in {"x86_64", "amd64"}
        else "x86_64-pc-linux-gnu"
    )
    spec = interval()
    del spec["test"]
    spec.update(target=triple, evidence=["formal_proof", "target_validation"])
    plan = compose(client, spec)
    assert plan["status"] == "compatible", plan
    assert len(plan["instantiations"]) == 3
    assert plan["plan_stats"]["test_executions"] == 0
    pending = plan["obligations"]
    assert pending[0] == {"code": "wrapper_test_required"}
    assert {o["subject"] for o in pending if o["code"] == "target_fixture_unverified"} == {
        step["subject"] for step in plan["steps"]
    }
    tx = client.call("begin")["tx"]
    client.call("batch", tx=tx, changes=plan["changes"])
    pin = {k: plan["resolution"][k] for k in ("id", "revision")}
    replay = client.call("stdlib.specialize", tx=tx, request={"resolution": pin}, verbose=True)
    assert replay["obligations"] == pending
    assert replay["stats"]["test_executions"] == 0
    emitted = client.call("compile", id=plan["entry"], tx=tx, triple=triple, verbose=True)
    assert emitted["resolutions"] == replay["selections"]
    assert emitted["stats"]["test_executions"] == 0
    client.call("abort", tx=tx)


def compose_interval(client):
    request = interval()
    plan = compose(client, request)
    assert not plan["obligations"] and len(plan["instantiations"]) == 3
    assert [s["key"] for s in plan["steps"]] == ["math.min", "math.max", "math.clamp"]
    assert all(len(s["evidence"]) == 2 for s in plan["resolution"]["manifest"]["steps"])
    repeated = compose(client, request)
    assert repeated["resolution"] == plan["resolution"] and repeated["changes"] == plan["changes"]
    assert not repeated["stats"]["solver_checks"] and not repeated["stats"]["test_executions"]
    assert not repeated["plan_stats"]["solver_checks"]
    stage(client, plan, commit=True)
    assert not compose(client, request)["changes"]
    rng = random.Random(17017)
    cases = [[rng.randrange(65536) for _ in range(3)] for _ in range(128)]
    cases += [[65535, 0, 65535], [0, 65535, 65535], [0, 0, 65535]]
    actual = client.call("execute", id=plan["entry"], inputs=cases)
    assert actual["results"] == [max(min(a, b), min(x, max(a, b))) for a, b, x in cases]
    for step in plan["steps"]:
        proof = client.call("stdlib.get_evidence", id=step["id"], verbose=True)["items"][0]
        law = next(p for p in proof["records"] if p["method"] == "formal_proof")
        assert law["status"] == "proven" and law["details"]["bindings"] == {"T": "u16"}
        assert law["details"]["theorem"] == step["checks"]["contract"]["theorem"]
    return plan, len(cases)


def replace_proof_pin(mcp, db, plan):
    """Review a new proof pin after changing the verifier, keeping the call graph."""
    pin = {k: plan["resolution"][k] for k in ("id", "revision")}
    options = (*FLAGS, "--solver-ms", "5000")
    with Client(mcp, db, *options, "--no-cache") as fresh:
        refused = fresh.call("stdlib.compose", request={"resolution": pin}, error=True)
        assert refused["error"] == "stale_resolution"
    with Client(mcp, db, *options) as client:
        call = client.call
        stale = call("stdlib.compose", request={"resolution": pin}, error=True)
        assert stale["error"] == "stale_resolution", stale
        # Plan without the old pin on a disposable draft. The original implementation,
        # theorem and test stay in place. A different body would conflict at this entry.
        drop = {"op": "graph.remove", "args": {"id": pin["id"], "if_revision": pin["revision"]}}
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[drop])
        request = plan["resolution"]["manifest"]["request"] | {"entry": plan["entry"]}
        revised = compose(client, request, tx=tx)
        assert revised["status"] == "compatible" and not revised["obligations"], revised
        assert revised["entry"] == plan["entry"]
        assert revised["resolution"]["id"] == pin["id"]
        assert revised["resolution"]["revision"] != pin["revision"]
        prior, current = (p["resolution"]["manifest"] for p in (plan, revised))
        assert prior["body"] == current["body"] and prior["request"] == current["request"]
        assert prior["contract"]["key"] != current["contract"]["key"]
        assert [c["args"]["kind"] for c in revised["changes"]] == ["environment"]
        call("abort", tx=tx)
        # Review and publish the replacement atomically.
        tx = call("begin")["tx"]
        batch = {"tx": tx, "changes": [drop, *revised["changes"]]}
        review = call("preview", **batch)
        call("batch", **batch, if_review=review["review"])
        assert call("commit", tx=tx)["ok"]
    for uncached in (False, True):
        with Client(mcp, db, *options, *(["--no-cache"] if uncached else [])) as client:
            replay = client.call(
                "stdlib.compose", request={"resolution": revised["resolution"]}, verbose=True
            )
            assert (
                replay["replayed"]
                and replay["entry"] == plan["entry"]
                and not replay["obligations"]
            )
            assert (replay["stats"]["solver_checks"] > 0) == uncached
            assert (
                client.call("stdlib.compose", request={"resolution": pin}, error=True)["error"]
                == "stale_resolution"
            )
            actual = client.call("execute", id=plan["entry"], args=[90, 8, 2])
            assert actual["result"] == 8 and actual["resolutions"] == replay["selections"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    cli, mcp = args.bin / "graphc", args.bin / "graph-mcp"
    with tempfile.TemporaryDirectory() as working:
        root = Path(working)
        db = root / "generic.sqlite"
        install(cli, db, root)
        with Client(mcp, db, *FLAGS) as client:
            table = discover(client)
            reject(client, table)
            sorted_cases = ordering(client)
            induction(client, table["collection.first_below"])
            foreign_instances(client)
            plan, cases = compose_interval(client)
            expected = client.call("compile", id=plan["entry"])
        for fresh in (False, True):
            with Client(mcp, db, *FLAGS, *(["--no-cache"] if fresh else [])) as client:
                replay = client.call(
                    "stdlib.specialize", request={"resolution": plan["resolution"]}
                )
                assert replay["replayed"] and not replay["changes"] and not replay["obligations"]
                built = client.call("compile", id=plan["entry"], verbose=True)
                assert expected["resolutions"] == built["resolutions"] == replay["selections"]
                assert expected["items"] == built["items"]
                stats = built["stats"]
                assert (stats["solver_checks"] > 0) == fresh
                assert (stats["test_executions"] > 0) == fresh
                assert (stats["compilation_executions"] > 0) == fresh
                if fresh:
                    assert stats["query_reused"] == 0
        replace_proof_pin(mcp, db, plan)
        print(
            json.dumps(
                {
                    "sort_cases": sorted_cases,
                    "range_cases": cases,
                    "generic_theorems": 7,
                    "entry": plan["entry"],
                }
            )
        )


if __name__ == "__main__":
    main()
