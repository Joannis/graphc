"""Exercise user-defined semantic parameters, solver reuse and failed obligations."""
import argparse
from copy import deepcopy
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client, run

a, b = ["arg", 0], ["arg", 1]


def param(name):
    return {"$param": name}


def template(name, parameters, inputs, output, effects, body):
    payload = {"format": "graphc.template/1", "version": 1, "parameters": parameters,
               "definition": {"interface": {"params": inputs, "result": output},
                              "effects": effects, "body": body}}
    return declaration(name, payload)


def declaration(name, payload):
    return {"op": "graph.create", "args": {"kind": "operation", "name": name,
                                            "id": "$" + name, "payload": payload}}


def stage(call, changes):
    tx = call("begin")["tx"]
    plan = call("preview", tx=tx, changes=changes)
    call("stage_review", tx=tx, review=plan["review"])
    call("commit", tx=tx)
    return plan.get("refs", {})


def main(tools, root):
    db = root / "templates.sqlite"
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    with Client(mcp, db, "--allow-spec-changes") as client:
        call = client.call
        sample = call("describe", topic="generics")
        precision = {"P": {"kind": "precision", "one_of": ["f32", "f64"]}}
        choice = {"kind": "ownership", "one_of": ["view", "owner"]}
        fn = {"kind": "function", "interface": {"params": ["i64"], "result": "i64"},
              "effects": param("E"), "laws": []}
        idle = deepcopy(sample["payload"])
        idle["parameters"]["F"]["laws"] = ["idempotent"]
        changes = [
            declaration("reduce", sample["payload"]),
            declaration("idem", idle),
            template("square", precision, [param("P")], param("P"), [], ["mul", a, a]),
            template("size", {"O": choice}, [{"$qualify": "O", "type": "bytes"}],
                     "i64", ["memory"], ["length", a]),
            template("apply", {"E": {"kind": "effects", "allow": ["output"]}, "F": fn},
                     ["i64"], "i64", param("E"), ["apply", param("F"), a]),
            create("sum", ["i64", "i64"], "i64", ["add", a, b], effects=[]),
            create("bad", ["i64", "i64"], "i64", ["sub", a, b], effects=[]),
            create("partial", ["i64", "i64"], "i64", ["div", a, b], effects=[]),
            create("min", ["i64", "i64"], "i64", ["if", ["lt", a, b], a, b], effects=[]),
            create("echo", ["i64"], "i64", trace("X", a), effects=["output"]),
            create("id", ["i64"], "i64", a, effects=[]),
        ]
        ids = stage(call, changes)
        base = dict(T="i64", N=3, E=[], F=ids["sum"])

        def check(name, bindings, **kwargs):
            return call("instantiate", id=ids[name], bindings=bindings, verbose=True, **kwargs)

        cold = check("reduce", base)
        assert cold["status"] == "checked" and len(cold["changes"]) == 2, cold
        assert {p["status"] for p in cold["laws"]} == {"proven"}
        assert cold["stats"]["solver_checks"] == 2
        # The law query depends on the concrete callback, never on this dimension.
        resize = check("reduce", dict(base, N=4))
        assert resize["laws"] == cold["laws"] and resize["entry"] != cold["entry"]
        assert resize["stats"]["solver_checks"] == 0
        assert resize["stats"]["queries"]["algebraic_law"]["reused"] == 2, resize
        for op in ("bad", "partial"):
            r = check("reduce", dict(base, F=ids[op]))
            assert r["status"] == "disproven" and not r["changes"] and "counterexample" in r["laws"][0], r
            witness = r["laws"][0]["counterexample"]
            if op == "partial":
                assert witness["reason"] == "guard"
                guard = call("execute", id=ids[op], args=witness["args"][:2], error=True)
                assert guard["error"] == "division"
                assert check("reduce", dict(base, F=ids[op], N=2))["laws"] == r["laws"]
        for name, binding in (("reduce", dict(base, E=["output"])), ("reduce", dict(base, N=0)),
                              ("reduce", dict(base, N=33)), ("reduce", dict(base, T="bytes")),
                              ("reduce", dict(base, F=ids["echo"])), ("reduce", dict(base, Z=0)),
                              ("apply", dict(E=[], F=ids["echo"])), ("square", dict(P="i64")),
                              ("size", dict(O="mut"))):
            check(name, binding, error=True)

        def concrete(name, **bindings):
            r = check(name, bindings)
            assert r["status"] == "checked", r
            stage(call, r["changes"])
            return r["entry"]

        stage(call, cold["changes"])
        assert not check("reduce", base)["changes"]
        assert call("explain", id=cold["manifest"])["cache_status"] == "current"
        assert check("idem", base)["status"] == "disproven"
        minimum = concrete("idem", **dict(base, F=ids["min"]))
        assert call("execute", id=minimum, args=[[2, 9, -8], 5])["result"] == -8
        assert call("execute", id=cold["entry"], args=[[1, 3, 5], 33])["result"] == 42
        unary = concrete("apply", E=["output"], F=ids["echo"])
        output = call("execute", id=unary, args=[27])
        assert output["output"]["data"] == "X" and output["result"] == 27
        assert call("execute", id=concrete("apply", E=[], F=ids["id"]), args=[42])["result"] == 42
        for p in ("f32", "f64"):
            assert call("execute", id=concrete("square", P=p), args=[2.5])["result"] == 6.25
        for o in ("view", "owner"):
            entry = concrete("size", O=o)
            assert call("execute", id=entry, args=[{"hex": "010203"}])["result"] == 3

        # No stale law evidence, even before a commit, and no unrelated rejection.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["sum"], body=["sub", a, b])
        r = check("reduce", base, tx=tx)
        assert r["status"] == "disproven" and not r["changes"] and r["stats"]["solver_checks"]
        assert call("compile", id=cold["entry"], tx=tx, error=True)["error"] == "generic"
        assert call("discover_invariants", id=cold["entry"], tx=tx, error=True)["error"] == "generic"
        assert call("execute", id=cold["entry"], args=[[1, 2, 3], 0], tx=tx,
                    error=True)["error"] == "generic"
        call("compile", id=minimum, tx=tx)
        fail = call("commit", tx=tx, error=True)
        assert fail["diagnostics"][0]["error"] == "generic", fail
        call("abort", tx=tx)
        for node, change in [(cold["entry"], {"body": b}),
                             (ids["reduce"], {"payload": {**sample["payload"], "version": 2}})]:
            tx = call("begin")["tx"]
            call("mutate", tx=tx, id=node, **change)
            assert call("commit", tx=tx, error=True)["diagnostics"][0]["error"] == "generic"
            call("abort", tx=tx)
        warm = check("reduce", base)
        assert warm["stats"]["query_executions"] == 0 and warm["artifact"] == cold["artifact"]
    with Client(mcp, db, "--no-cache") as client:
        fresh = client.call("instantiate", id=ids["reduce"], bindings=base)
        assert fresh["artifact"] == warm["artifact"] and fresh["laws"] == warm["laws"]
        assert fresh["stats"]["query_reused"] == 0 and fresh["stats"]["solver_checks"] == 2, fresh["stats"]
    assert run(root, cli, "verify", db, "--verbose")["stats"]["solver_checks"] == 0
    assert run(root, cli, "verify", db, "--no-cache")["stats"]["solver_checks"] == 3


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
