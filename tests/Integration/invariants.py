"""Discover facts, stage independent claims and reuse their induction checks."""
import argparse
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client
from specializations import a, b, stage


bound = 16 * 1024 * 1024
pre = ["and", ["ge", a, 0], ["le", a, bound]]
s, k, out = ["local", 0], ["local", 1], ["result"]
law = ["eq", out, a]
exact = ["eq", s, k]


def loop(delta=1):
    return ["fold", bound, a, 0, ["add", s, delta]]


def modular(mcp, db):
    flags = ["--allow-spec-changes", "--solver-ms", "12000"]
    kinds = ("u8", "i8", "u16", "i16", "u32", "i32", "u64", "i64")

    def lane(t, n):
        return n if t == "i64" else ["literal", t, n]

    def narrow(t, expr):
        return expr if t == "i64" else ["cast", t, expr]

    with Client(mcp, db, *flags) as client:
        call = client.call
        changes = [
            create("step" + t, ["i64"], t,
                   ["fold", bound, a, lane(t, 11), ["add", s, lane(t, 3)]], effects=[])
            for t in kinds
        ]
        mixed = {"record": {"count": "u8", "balance": "i16"}}
        seed = ["record", {"count": lane("u8", 0), "balance": lane("i16", -2)}]
        step = ["record", {"count": ["add", ["field", s, "count"], lane("u8", 1)],
                           "balance": ["sub", ["field", s, "balance"], lane("i16", 5)]}]
        ids = stage(call, changes + [
            create("mixed", ["i64"], mixed, ["fold", bound, a, seed, step], effects=[]),
            create("index", ["i64"], "u16",
                   ["fold", bound, a, lane("u16", 0), ["cast", "u16", ["add", k, 1]]], effects=[]),
            create("triangle", ["i64"], "u8",
                   ["fold", 50, a, lane("u8", 0), ["add", s, narrow("u8", k)]], effects=[]),
            create("squares", ["i64"], "i64",
                   ["fold", 64, a, 0, ["add", s, ["add", ["mul", 2, k], 1]]], effects=[]),
            create("squaresU8", ["i64"], "u8", ["fold", 64, a, lane("u8", 0),
                   ["add", s, ["add", ["mul", lane("u8", 2), narrow("u8", k)], lane("u8", 1)]]],
                   effects=[]),
            create("nearSquares", ["i64"], "i64",
                   ["fold", 64, a, 0, ["add", s, ["add", ["mul", 2, k], 2]]], effects=[]),
            create("odd", ["u8"], "u8", ["bit_or", a, lane("u8", 1)], effects=[]),
            create("eachNarrow", ["i64"], "i8",
                   ["each", ["range", 0, a], lane("i8", 0), ["sub", s, lane("i8", 1)]],
                   effects=["memory"]),
        ])
        for t in kinds:
            fn = ids["step" + t]
            discovery = call("discover_invariants", id=fn, request={"requires": pre})
            assert discovery["status"] == "proven", (t, discovery)
            def predicted(index):
                return ["add", lane(t, 11), ["mul", narrow(t, index), lane(t, 3)]]

            assert discovery["invariant"] == ["eq", s, predicted(k)]
            assert discovery["ensures"] == ["eq", out, predicted(a)]
            if t == "u8":
                warm = call("discover_invariants", id=fn, request={"requires": pre})
                assert warm["artifact"] == discovery["artifact"] and not warm["stats"]["query_executions"]
                # Expanding the result to i64 cannot undo the modular wrap.
                wrong = ["eq", ["cast", "i64", out], ["add", 11, ["mul", a, 3]]]
                refused = call("discover_invariants", id=fn,
                               request={"requires": pre, "ensures": wrong})
                assert not refused["established"] and "changes" not in refused, refused
                assert call("execute", id=fn, args=[100])["result"] == 55
        square_request = {"requires": ["and", ["ge", a, 0], ["le", a, 64]], "limit": 1}
        squares = call("discover_invariants", id=ids["squares"], request=square_request)
        assert squares["status"] == "proven" and squares["attempts"] == 1, squares
        assert squares["ensures"] == ["eq", out, ["mul", a, a]]
        assert squares["invariant"] == ["eq", s, ["mul", k, k]]
        warm_squares = call("discover_invariants", id=ids["squares"], request=square_request)
        assert warm_squares["artifact"] == squares["artifact"] and not warm_squares["stats"]["query_executions"]
        wrapped = call("discover_invariants", id=ids["squaresU8"], request=square_request)
        assert wrapped["status"] == "proven", wrapped
        assert wrapped["ensures"] == ["eq", out, ["mul", narrow("u8", a), narrow("u8", a)]]
        wrong = call("discover_invariants", id=ids["nearSquares"],
                     request={**square_request, "hints": [squares["invariant"]]})
        assert wrong["status"] != "proven", wrong
        odd = call("discover_invariants", id=ids["odd"])
        assert ["ne", out, lane("u8", 0)] in odd["facts"]
        # At 17 the product is 272. Truncating before the division would give 8.
        triangle = call("discover_invariants", id=ids["triangle"],
                        request={"requires": ["and", ["ge", a, 0], ["le", a, 50]]})
        total = ["div", ["mul", a, ["sub", a, 1]], 2]
        assert triangle["ensures"] == ["eq", out, narrow("u8", total)]
        created = stage(call, triangle["changes"])
        assert call("verify", id=created["inferred"])["ok"]
        assert call("execute", id=ids["triangle"], args=[17])["result"] == 136

        for key in ("mixed", "index", "eachNarrow"):
            discovered = call("discover_invariants", id=ids[key], request={"requires": pre})
            assert discovered["status"] == "proven", (key, discovered)
            assert discovered["ensures"] is not True
            if key == "mixed":
                assert discovered["invariant"][0] == "and"
            created = stage(call, discovered["changes"])
            assert call("verify", id=created["inferred"])["ok"]
        assert call("execute", id=ids["mixed"], args=[70000])["result"] == {
            "count": 112, "balance": -22322}
        assert call("execute", id=ids["index"], args=[70000])["result"] == 4464
        assert call("execute", id=ids["eachNarrow"], args=[255])["result"] == 1
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("discover_invariants", id=ids["stepu8"], request={"requires": pre})
        assert fresh["artifact"] == warm["artifact"] and fresh["stats"]["solver_checks"] > 0
        assert not fresh["stats"]["query_reused"]


def main(tools, root):
    db = root / "invariants.sqlite"
    mcp = tools / "graph-mcp"
    modular(mcp, root / "modular.sqlite")
    flags = ["--allow-spec-changes", "--solver-ms", "12000"]
    select = ["if", ["lt", a, b], a, b]
    pair = {"record": {"count": "i64", "value": "i64"}}

    def field(name):
        return ["field", s, name]

    both = ["fold", bound, a, ["record", {"count": 0, "value": b}],
            ["record", {"count": ["add", field("count"), 1],
                        "value": ["sub", field("value"), 3]}]]
    steps = ["each", ["range", 0, a], 0, ["if", ["ge", k, 7], ["add", s, 1], s]]
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="invariants")
        ids = stage(call, [
            create("count", ["i64"], "i64", loop(), effects=[]),
            create("offset", ["i64", "i64"], "i64", ["field", both, "value"], effects=[]),
            create("pair", ["i64", "i64"], pair, both, effects=[]),
            create("select", ["i64", "i64"], "i64", select, effects=[]),
            create("squared", ["i64", "i64"], "i64", ["let", select, ["mul", s, s]], effects=[]),
            create("each", ["i64"], "i64", steps, effects=["memory"]),
            create("guard", ["i64"], "i64", ["fold", bound, a, 0, ["div", s, k]], effects=[]),
            create("choose", ["i64"], "i64", ["if", ["gt", a, 0], loop(), 0], effects=[]),
            create("echo", ["i64"], "i64", trace("X", a), effects=["output"]),
            {"op": "graph.create", "args": {"kind": "contract", "id": "$claim",
             "payload": {"subject": "$count", "invariant": exact, "contract": {"requires": pre, "ensures": law,
                                                         "assumptions": []}}}},
        ])

        def infer(key, **params):
            return call("discover_invariants", id=ids[key], request=params)

        tx = call("begin")["tx"]
        raw = call("query", id=ids["claim"], fields=["payload"])["payload"]
        del raw["invariant"]
        call("mutate", tx=tx, id=ids["claim"], payload=raw)
        assert not call("verify", id=ids["claim"], tx=tx, error=True)["ok"]
        repaired = call("discover_invariants", id=ids["claim"], tx=tx)
        assert repaired["status"] == "proven" and repaired["invariant"] == exact
        call("mutate", tx=tx, id=ids["claim"], payload={**raw, "invariant": repaired["invariant"]})
        assert call("verify", id=ids["claim"], tx=tx)["ok"]
        call("abort", tx=tx)
        proposed = infer("claim")
        assert proposed["format"] == guide["format"]
        assert proposed["status"] == "proven" and proposed["invariant"] == exact, proposed
        assert proposed["requested"] and proposed["ensures"] == law
        warm = infer("claim")
        assert warm["artifact"] == proposed["artifact"] and warm["stats"]["query_executions"] == 0
        assert call("explain", id=ids["claim"], query="discover_invariants")["cache_status"] == "current"
        reusable = infer("count", requires=pre)
        assert reusable["invariant"] == exact and reusable["ensures"] == law
        assert reusable["stats"]["solver_checks"] == 0 and not reusable["requested"]
        carried = infer("count", requires=pre, hints=[["eq", s, -1]])
        assert carried["invariant"] == exact and carried["rejected"] > 0
        for key in ("claim", "pair", "offset", "each", "select"):
            req = {} if key in ("claim", "select") else {"requires": pre}
            if key == "offset":
                req["ensures"] = ["eq", out, ["sub", b, ["mul", a, 3]]]
            proof = infer(key, **req)
            assert proof["status"] == "proven", (key, proof)
            if key in ("offset", "pair"):
                assert proof["invariant"][0] == "and"
            if key == "each":
                assert proof["invariant"] == ["and", ["ge", s, 0], ["le", s, k]]
            if key == "select":
                assert ["le", out, b] in proof["facts"] and ["le", out, a] in proof["facts"]
            tx = call("begin")["tx"]
            draft = call("preview", tx=tx, changes=proof["changes"])
            call("stage_review", tx=tx, review=draft["review"])
            verified = call("verify", tx=tx, id=draft["refs"]["inferred"])
            assert verified["ok"], verified
            call("abort", tx=tx)
        assert call("execute", id=ids["pair"], args=[1000000, 4])["result"] == {
            "count": 1000000, "value": -2999996}
        assert call("execute", id=ids["each"], args=[1000000])["result"] == 999993
        intermediate = infer("squared", site=2)
        assert ["le", out, b] in intermediate["facts"] and "changes" not in intermediate
        unjustified = infer("count", requires=pre, ensures=["eq", out, -1])
        assert unjustified["status"] == "partial" and exact in unjustified["facts"]
        assert not unjustified["established"] and "changes" not in unjustified
        assert infer("count", requires=False)["status"] == "empty_domain"
        for key in ("guard", "count", "choose", "echo"):
            bad = infer(key)
            assert not bad["established"] and "changes" not in bad, bad
        assert not infer("guard", requires=pre)["established"]
        for req in ({"limit": 33}, {"unknown": True}, {"hints": [s]}, {"site": 987}):
            call("discover_invariants", id=ids["count"], request=req, error=True)
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["count"], body=loop(2))
        changed = call("discover_invariants", id=ids["claim"], tx=tx)
        assert changed["key"] != proposed["key"] and not changed["established"]
        new = call("discover_invariants", id=ids["count"], tx=tx, request={"requires": pre})
        assert new["ensures"] == ["eq", out, ["mul", a, 2]]
        call("abort", tx=tx)

    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("discover_invariants", id=ids["claim"])
        assert fresh["artifact"] == proposed["artifact"] and fresh["stats"]["query_reused"] == 0
        assert fresh["stats"]["solver_checks"] > 0
    with Client(mcp, db, "--solver-rlimit", "1") as client:
        scarce = client.call("discover_invariants", id=ids["claim"])
        assert scarce["status"] == "unknown" and not scarce["reusable"], scarce


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
