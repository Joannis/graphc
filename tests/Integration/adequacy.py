"""Check the admitted relation independently of implementation correctness."""
import argparse
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client
from specializations import a, b, stage


out = ["result"]
equals = ["eq", out, a]


def contract(subject, post):
    return {"op": "graph.create", "args": {"kind": "contract", "id": "$relation",
            "payload": {"subject": "$" + subject, "contract": {
                "requires": True, "ensures": post, "assumptions": []}}}}


def main(tools, root):
    db = root / "adequacy.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--allow-spec-changes", "--solver-ms", "12000"]
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="adequacy")
        ids = stage(call, [
            create("choose", ["i64", "i64"], "i64", a, effects=[]),
            create("boolfn", ["bool"], "bool", a, effects=[]),
            create("emit", ["i64"], "i64", trace("X", a), effects=["output"]),
            create("enum", [], {"enum": ["only"]}, ["literal", {"enum": ["only"]}, "only"], effects=[]),
            contract("choose", True),
        ])
        node = ids["relation"]
        assert call("verify", id=node)["ok"]
        broad = call("adequacy", id=node)
        assert not broad["implementation_checked"] and broad["status"] == "unconstrained", broad
        assert broad["format"] == guide["format"]
        weak = broad["checks"]["unique"]["counterexample"]
        assert weak["result"] == 0 and weak["alternative"] == 1 and weak["canonical"]
        assert broad["checks"]["total"]["status"] == "proven"
        warm = call("adequacy", id=node)
        assert warm["artifact"] == broad["artifact"] and warm["stats"]["query_executions"] == 0
        assert call("explain", id=node, query="spec_adequacy")["cache_status"] == "current"
        challenge = {"intent": equals, "influence": True}
        gap = call("adequacy", id=node, request=challenge)
        assert gap["status"] == "violates_intent", gap
        witness = gap["checks"]["implies_intent"]["counterexample"]
        assert witness["args"][0] != witness["result"]
        assert gap["checks"]["depends_on_0"]["status"] == "disproven"
        constant = gap["checks"]["constant_possible"]["witness"]
        assert constant["result"] == 0
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["choose"], body=constant["body"])
        assert call("verify", tx=tx, id=node)["ok"]
        assert call("execute", tx=tx, id=ids["choose"], args=[7, 2])["result"] == 0
        call("abort", tx=tx)
        assert call("explain", id=node, query="spec_adequacy", request=challenge)["cache_status"] == "current"

        def classify(expected, ensures, pre=True, fn="choose", **fields):
            req = {"requires": pre, "ensures": ensures, **fields}
            result = call("adequacy", id=ids[fn], request=req)
            assert result["status"] == expected, result
            return result["checks"]

        exact = classify("determinate", equals, intent=equals, influence=True)
        assert exact["depends_on_0"]["status"] == "proven"
        assert exact["constant_possible"]["status"] == "disproven"
        assert exact["depends_on_1"]["status"] == "disproven"
        classify("determinate", True, fn="enum")
        classify("determinate", ["eq", out, ["not", a]], fn="boolfn")
        classify("empty_domain", equals, False)
        classify("inconsistent", False)
        classify("inconsistent", ["eq", out, ["proof_index"]])
        classify("determinate", ["or", ["ne", ["proof_index"], 3], equals])
        ambiguous = classify("ambiguous", ["or", ["eq", out, 3], ["eq", out, 5]])
        exemplar = ambiguous["unique"]["counterexample"]
        assert {exemplar["result"], exemplar["alternative"]} == {3, 5}
        partial = classify("partial", ["and", ["ne", a, 0], equals])
        assert partial["total"]["counterexample"]["args"][0] == 0
        bad = classify("invalid_precondition", equals, ["ge", ["div", a, b], 0])
        assert bad["precondition_defined"]["counterexample"]["args"][1] == 0

        # Clause-attribution adequacy fixture
        c1 = ["or", ["not", a], out]
        c2 = ["or", a, ["not", out]]
        conjunction = ["and", c1, c2]

        # Determinate with both clauses
        det = classify("determinate", conjunction, fn="boolfn")
        assert det["total"]["status"] == "proven"
        assert det["unique"]["status"] == "proven"

        # Dropping C1 gives uniqueness counterexample with args=[true]
        drop_c1 = classify("ambiguous", c2, fn="boolfn")
        assert drop_c1["unique"]["counterexample"]["args"][0] is True

        # Dropping C2 gives uniqueness counterexample with args=[false]
        drop_c2 = classify("ambiguous", c1, fn="boolfn")
        assert drop_c2["unique"]["counterexample"]["args"][0] is False

        # Adding a redundant duplicate keeps determinacy
        with_dup = classify("determinate", ["and", conjunction, c1], fn="boolfn")
        assert with_dup["total"]["status"] == "proven"
        assert with_dup["unique"]["status"] == "proven"

        # Removing the duplicate (back to conjunction) keeps determinacy
        without_dup = classify("determinate", conjunction, fn="boolfn")
        assert without_dup["total"]["status"] == "proven"
        assert without_dup["unique"]["status"] == "proven"

        assert call("adequacy", id=ids["emit"], request={"ensures": equals})["status"] == "unsupported"
        call("adequacy", id=node, request={"ensures": True}, error=True)
        call("adequacy", id=ids["choose"], request={"ensures": ["add", out, 1]}, error=True)
        # Replacing a body does not change the relation. Editing the guarantee does.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["choose"], body=b)
        same = call("adequacy", tx=tx, id=node, request=challenge)
        assert same["key"] == gap["key"] and same["stats"]["query_executions"] == 0
        payload = call("query", tx=tx, id=node, fields=["payload"])["payload"]
        payload["contract"]["ensures"] = equals
        call("mutate", tx=tx, id=node, payload=payload)
        narrowed = call("adequacy", tx=tx, id=node, request=challenge)
        assert narrowed["status"] == "determinate" and narrowed["key"] != gap["key"]
        assert not call("verify", tx=tx, id=node, error=True)["ok"]
        call("abort", tx=tx)

    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("adequacy", id=node, request=challenge)
        assert fresh["artifact"] == gap["artifact"] and fresh["checks"] == gap["checks"]
        assert fresh["stats"]["query_reused"] == 0 and fresh["stats"]["solver_checks"] > 0
    with Client(mcp, db, "--solver-rlimit", "1") as client:
        scarce = client.call("adequacy", id=ids["choose"], request={"ensures": equals})
        assert scarce["status"] == "unknown" and not scarce["reusable"], scarce


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
