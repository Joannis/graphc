"""Preserve old array contents and real ownership across imports, loans, moves and calls."""
import argparse
from pathlib import Path
import tempfile

from certificates import claim, out
from flow import a, create
from service import Client
from specializations import stage

local, prior = ["local", 0], ["local", 1]
n, limit, peak, used = ["length", a], ["memory_limit"], ["memory_peak"], ["memory_used"]
index = ["proof_index"]
view = {"view": "bytes"}
memory = ["memory"]
admit = ["add", 48, n]
capacity = ["add", 96, ["mul", 2, n]]
old = ["at", a, index]


def contents(value):
    return ["and", ["eq", ["length", out], n],
            ["if", ["and", ["ge", index, 0], ["lt", index, n]],
             ["eq", ["at", out, index], value], True]]


def body(typ):
    return ["let", ["alloc", typ, n],
            ["let", ["mut", local, ["extend", local, a]], ["move", prior]]]


def main(tools, root):
    db, mcp = root / "storage.sqlite", tools / "graph-mcp"
    flags = ["--allow-spec-changes", "--solver-ms", "12000"]
    enough = ["ge", limit, capacity]
    fit = ["ge", limit, admit]
    nonempty = ["and", fit, ["gt", n, 0]]
    exact = ["and", contents(old), ["and", ["eq", used, capacity], ["eq", peak, capacity]]]
    edit = ["let", ["mut", a, ["put", local, 0, 66]], ["move", a]]
    edited = ["and", ["eq", used, admit], contents(["if", ["eq", index, 0], 66, old])]
    passthrough = ["let", ["call", "$edit", ["move", a]], ["move", local]]
    release = ["let", ["call", "$copy", a], ["length", local]]
    mut = {"mut": "bytes"}
    wrapped = ["let", ["mut", a, ["call", "$place", local]], ["move", a]]
    vector = {"vector": "i64"}
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        nested = claim("wrapperLaw", "wrapper", edited, nonempty, ["editLaw"])
        nested["args"]["payload"]["arena_calls"] = ["$editLaw"]
        ids = stage(call, [
            create("copy", [view], "bytes", body("bytes"), effects=memory),
            claim("copied", "copy", exact, enough),
            create("consumed", ["bytes"], "i64", n, effects=memory),
            claim("released", "consumed", ["and", ["eq", out, n], ["eq", used, 0]], fit),
            create("release", [view], "i64", release, effects=memory),
            create("edit", ["bytes"], "bytes", edit, effects=memory),
            claim("editLaw", "edit", edited, nonempty),
            create("wrapper", ["bytes"], "bytes", passthrough, effects=memory), nested,
            create("place", [mut], "i64", ["put", a, 0, 66], effects=memory),
            create("loan", ["bytes"], "bytes", wrapped, effects=memory),
            create("points", [{"view":"string"}], "string", body("string"), effects=memory),
            create("values", [{"view":vector}], vector, body(vector), effects=memory),
            create("tryGrow", ["bytes"], "bytes",
                   ["let", ["mut", a, ["try_push", local, 65]], ["move", a]], effects=memory),
            create("utf", [], "string", ["text_literal", "λ🦔"], effects=memory),
            create("octets", [], "bytes", ["bytes_literal", "λ🦔"], effects=memory),
            create("either", [], "bytes", ["try_alloc", ["bytes_literal", "ab"],
                   ["move", local], ["bytes_literal", ""]], effects=memory),
            create("swap", ["i64"], "bytes", ["fold", 4, a,
                   ["bytes_literal", "a"], ["bytes_literal", "bc"]], effects=memory),
            create("accumulate", ["i64"], "bytes", ["fold", 4, a,
                   ["alloc", "bytes", 4],
                   ["let", ["mut", local, ["push", local, ["local", 2]]],
                    ["move", prior]]], effects=memory),
            create("choice", [view,"bool"], "bytes",
                   ["if", ["arg", 1], body("bytes"), ["bytes_literal","!"]], effects=memory),
            create("uncertain", ["bool"], "bytes", ["if", a, ["alloc", "bytes", 1],
                   ["alloc", "bytes", 2]], effects=memory),
        ])
        proof = call("verify", verbose=True)
        assert not proof["stats"]["query_executions"]
        data = {x["obligation"]:x["details"] for x in proof["results"]}
        assert all(x["memory_scope"] == "fresh_arena" for x in data.values())
        assert data[ids["wrapperLaw"]]["expanded_obligations"] == [ids["editLaw"]]
        for name in ("copied", "released", "editLaw", "wrapperLaw"):
            assert call("smt", id=ids[name])["memory_scope"] == "fresh_arena"

        def check(name, pre, post, status="proven", **opts):
            r = call("verify_behavior", id=ids[name], request={"requires":pre, "ensures":post}, **opts)
            assert r["status"] == status, (name, post, r)
            return r

        verified = check("copy", enough, exact)
        assert verified["fresh_arena"] and verified["reusable"]
        assert not check("copy", enough, exact)["stats"]["solver_checks"]
        check("consumed", fit, ["eq", used, 0])
        check("release", enough, ["and", ["eq", used, admit], ["eq", peak, capacity]])
        for name in ("edit", "wrapper", "loan"):
            check(name, nonempty, edited)
            false = check(name, nonempty, contents(old), "disproven")["counterexample"]
            assert false["canonical"] and false["memory_bytes"] == 49, false
            assert false["args"] == [{"hex": "00"}] and false["actual"] == {"hex": "42"}
            replay = call("execute", id=ids[name], args=false["args"], memory_bytes=49)
            assert replay["result"] == false["actual"]
        # Import consumes space even when the argument is empty. The later
        # allocation fails independently when only the first descriptor fits.
        for pre, budget, reason in [(True, 0, "argument_import"), (fit, 48, "allocation")]:
            failure = check("copy", pre, exact, "disproven")["counterexample"]
            assert failure["memory_bytes"] == budget and failure["reason"] == reason, failure
            assert failure["args"] == [{"hex": ""}]
            err = call("execute", id=ids["copy"], args=failure["args"], memory_bytes=budget, error=True)
            assert err["error"] == "allocation", err

        check("uncertain", ["ge", limit, 50],
              ["eq", used, ["if", a, 49, 50]])
        check("choice", ["ge", limit, ["add", capacity, 1]],
              ["if", ["arg",1], contents(old), ["eq", ["at", out, 0], 33]])
        for name, value, size, last, expected in [
            ("utf", "λ🦔", 56, 1, ord("🦔")), ("octets", {"hex":"λ🦔".encode().hex()},54,5,148)
        ]:
            check(name, ["ge", limit, size], ["and", ["eq", used, size],
                  ["eq", ["at", out, last], expected]])
            assert call("execute", id=ids[name], args=[], memory_bytes=size)["result"] == value
        check("either", ["ge", limit, 48], ["eq", ["length", out],
              ["if", ["ge", limit, 50], 2, 0]])
        for cost, expected in [(48, ""), (49, ""), (50, "6162")]:
            assert call("execute", id=ids["either"], args=[], memory_bytes=cost)["result"] == {"hex":expected}
        small = ["and", ["ge", a, 0], ["le", a, 4]]
        check("swap", ["and", small, ["ge", limit, 100]],
              ["and", ["eq", used, ["if", ["eq", a, 0], 49, 50]],
               ["eq", peak, ["if", ["eq", a, 0], 49, ["if", ["eq", a, 1], 99, 100]]]])
        check("accumulate", ["and", small, ["ge", limit, 52]],
              ["and", ["eq", ["length", out], a],
               ["if", ["and", ["ge", index, 0], ["lt", index, a]],
                ["eq", ["at", out, index], index], True]])
        for i in range(5):
            swap = call("execute", id=ids["swap"], args=[i], memory_bytes=100)
            assert swap["memory"]["peak_bytes"] == [49,99,100,100,100][i], swap
            acc = call("execute", id=ids["accumulate"], args=[i], memory_bytes=52)
            assert acc["result"] == {"hex":bytes(range(i)).hex()}

        for name, item, size, stride in [("copy", {"hex":"0001ff"}, 3, 1),
                                       ("points", "㍿🦔", 2, 4), ("values", [1,-2,3], 3, 8)]:
            required = ["add", 96, ["mul", 2*stride, n]]
            # Prove each conjunct under the same budget assumption so the
            # solver can check indexed Unicode contents independently.
            enough_space = ["ge", limit, required]
            _, length_check, item_check = contents(old)
            check(name, enough_space, length_check)
            check(name, enough_space, item_check)
            check(name, enough_space, ["eq", used, required])
            cost = 96 + 2*stride*size
            actual = call("execute", id=ids[name], args=[item], memory_bytes=cost)
            if name == "copy":
                assert actual["result"]["hex"].lower() == item["hex"]
            else:
                assert actual["result"] == item
            assert actual["memory"]["peak_bytes"] == cost
        copy = call("execute", id=ids["copy"], args=[{"hex": "7a"*4096}], memory_bytes=8288)
        assert len(copy["result"]["hex"]) == 8192
        # Including the descriptor and the current capacity, denial must
        # preserve the old prefix and return the input owner unchanged.
        check("tryGrow", fit, ["and", ["eq", ["length", out], ["if", ["gt", limit, admit],
              ["add", n, 1], n]], ["if", ["and", ["ge", index, 0], ["lt", index, n]],
                                    ["eq", ["at", out, index], old], True]])
        for budget, expected in [(49,"42"), (50,"4241")]:
            assert call("execute", id=ids["tryGrow"], args=[{"hex":"42"}],
                        memory_bytes=budget)["result"] == {"hex":expected}

        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["edit"], body=["move", a])
        broken = check("wrapper", nonempty, edited, "disproven", tx=tx)
        assert broken["counterexample"]["actual"] == {"hex":"00"}
        assert not call("commit", tx=tx, error=True)["ok"]
        call("abort", tx=tx)
        assert not check("wrapper", nonempty, edited)["stats"]["query_executions"]
        # Fresh entry theorems are not general summaries.
        tx = call("begin")["tx"]
        statement = call("query", id=ids["wrapperLaw"], fields=["payload"])["payload"]
        del statement["arena_calls"]
        call("mutate", tx=tx, id=ids["wrapperLaw"], payload=statement)
        denied = call("verify", tx=tx, id=ids["wrapperLaw"], verbose=True, error=True)
        assert denied["results"][0]["status"] == "unsupported"
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("verify", verbose=True)
        assert fresh["results"] == proof["results"] and fresh["stats"]["solver_checks"] > 0
        assert not fresh["stats"]["query_reused"]
        cold = agent.call("verify_behavior", id=ids["copy"], request={"requires":enough,"ensures":exact})
        assert cold["artifact"] == verified["artifact"] and cold["key"] == verified["key"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
