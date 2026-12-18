"""Executable forward differentiation and graph-level provenance."""
import argparse
from pathlib import Path
import math
import random
import tempfile

from flow import create, trace
from service import Client, run
from specializations import stage

a, b = ["arg", 0], ["arg", 1]
v = {"array": "f64", "length": 3}
point = {"record": {"x": "f64", "y": "f64", "z": "bool"}}


def dual(p, t):
    return {"primal": p, "tangent": t}


def main(tools, root):
    db = root / "ad.sqlite"
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    with Client(mcp, db, "--allow-spec-changes") as client:
        call = client.call
        sample = call("describe", topic="differentiation")["payload"]
        square = ["mul", a, a]
        builtin = ["call", "$square", ["sub", a, 1.0]]
        loss = ["let", builtin, ["add", ["local", 0], ["div", ["mul", a, b], 2.0]]]
        index, acc = ["local", 1], ["local", 0]
        dot = ["fold", 3, 3, 0.0, ["add", acc, ["mul", ["at", a, index], ["at", b, index]]]]
        piecewise = ["if", ["gt", a, 0.0], ["call", "$square", a], ["sub", 0.0, a]]
        x, y = ["field", a, "x"], ["field", a, "y"]
        ids = stage(call, [
            create("product", ["f64"] * 2, "f64", sample["body"], effects=[]),
            create("square", ["f64"], "f64", square, effects=[]),
            create("loss", ["f64"] * 2, "f64", loss, effects=[]),
            create("piecewise", ["f64"], "f64", piecewise, effects=[]),
            create("dot", [v, v], "f64", dot, effects=[]),
            create("project", [point], "f64", ["if", ["field", a, "z"], x, ["mul", x, y]], effects=[]),
            create("powers", [v], v, ["map", "$square", a]),
            create("fp", ["f32"], "f32", square, effects=[]),
            create("checked", ["f64"], "f64", ["assert", ["gt", a, 0.0], ["div", 4.0, a]], effects=[]),
            create("passive", ["i64"], "i64", a, effects=[]),
            create("io", ["f64"], "f64", trace("X", a), effects=["output"]),
            create("rec", ["f64"], "f64", ["call", "$rec", a], effects=[]),
            create("discontinuous", ["f64"], "f64", ["cast", "f64", ["cast", "i64", a]], effects=[]),
        ])

        def derive(name, **request):
            plan = call("differentiate", id=ids[name], request=request)
            assert plan["sources"][ids[name]]["dual"]
            if plan["changes"]:
                stage(call, plan["changes"])
            return plan

        def execute(key, *args):
            return call("execute", id=key, args=args)["result"]

        simple = derive("product")["entry"]
        assert execute(simple, 4.0, 7.0) == {"value": 28.0, "d0": 7.0, "d1": 4.0}
        plan = derive("loss")
        assert len(plan["sources"]) == 2
        grad = plan["entry"]
        rng = random.Random(631)
        rows = [[rng.uniform(-5, 5), rng.uniform(-5, 5)] for _ in range(24)]
        values = call("execute", id=grad, inputs=rows)["results"]
        h = 1e-5
        samples = [[i + dx, j + dy] for i, j in rows
                   for dx, dy in [(h, 0), (-h, 0), (0, h), (0, -h)]]
        raw = call("execute", id=ids["loss"], inputs=samples)["results"]
        for k, ((i, j), r) in enumerate(zip(rows, values)):
            assert math.isclose(r["value"], (i-1)**2 + i*j/2, abs_tol=1e-12)
            assert math.isclose(r["d0"], 2*(i-1)+j/2, abs_tol=1e-12)
            assert math.isclose(r["d1"], i/2, abs_tol=1e-12)
            for column in range(2):
                start = 4*k+2*column
                assert math.isclose((raw[start]-raw[start+1])/(2*h), r[f"d{column}"], abs_tol=1e-8)
        partial = derive("loss", mode="partial", coordinate=1)
        assert len(partial["changes"]) == 2
        assert execute(partial["entry"], -5.0, 8.0) == -2.5
        jvp = derive("loss", mode="jvp")
        assert execute(jvp["entry"], dual(3.0, 4.0), dual(2.0, 7.0)) == dual(7.0, 30.5)
        vector = derive("powers", mode="jvp")["entry"]
        assert execute(vector, [dual(1.0, 2.0), dual(-2.0, 3.0), dual(3.0, 0.0)]) == [
            dual(1.0, 4.0), dual(4.0, -12.0), dual(9.0, 0.0)]
        p = derive("piecewise")["entry"]
        assert [execute(p, i)["d0"] for i in [-2.0, 0.0, 2.0]] == [-1.0, -1.0, 4.0]
        lhs, rhs = [1.0, 2.0, 3.0], [4.0, -1.0, 5.0]
        assert execute(derive("dot")["entry"], lhs, rhs) == {"value": 17.0, "d0": rhs, "d1": lhs}
        assert execute(derive("project")["entry"], {"x": 4.0, "y": 2.0, "z": False}) == {
            "value": 8.0, "d0": {"x": 2.0, "y": 4.0}}
        assert execute(derive("fp")["entry"], -3.25) == {"value": 10.5625, "d0": -6.5}
        guard = derive("checked")["entry"]
        assert execute(guard, 2.0) == {"value": 2.0, "d0": -1.0}
        assert call("execute", id=guard, args=[0.0], error=True)["error"] == "assertion"
        for name, request in [("io", {}), ("rec", {}), ("powers", {}), ("discontinuous", {}),
                              ("passive", {"mode": "jvp"}),
                              ("loss", {"mode": "partial", "coordinate": 2}), ("fp", {"mode": "foo"})]:
            error = call("differentiate", id=ids[name], request=request, error=True)
            assert error["error"] == "differentiation", error
        warm = derive("loss")
        assert warm["artifact"] == plan["artifact"] and not warm["changes"]
        assert warm["stats"]["query_executions"] == 0
        assert call("explain", id=plan["manifest"])["cache_status"] == "current"
        # Editing either side breaks provenance. Independent derivatives still run.
        for key, body in [(ids["square"], ["add", a, a]),
                          (plan["sources"][ids["square"]]["dual"], a)]:
            tx = call("begin")["tx"]
            call("mutate", tx=tx, id=key, body=body)
            error = call("execute", tx=tx, id=grad, args=[1.0, 2.0], error=True)
            assert error["error"] == "differentiation", error
            assert call("execute", tx=tx, id=simple, args=[1.0, 2.0])["result"]["d0"] == 2.0
            assert call("commit", tx=tx, error=True)["diagnostics"][0]["error"] == "differentiation"
            call("abort", tx=tx)
    with Client(mcp, db, "--no-cache") as client:
        fresh = client.call("differentiate", id=ids["loss"])
        assert fresh["artifact"] == plan["artifact"] and fresh["stats"]["query_reused"] == 0
        assert client.call("execute", id=grad, inputs=rows)["results"] == values
    exe = root / "gradient"
    run(root, cli, "build", db, "-O2", "--root", grad, "--exe", exe)
    assert run(root, exe, "3.0", "2.0") == {"value": 7.0, "d0": 5.0, "d1": 1.5}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
