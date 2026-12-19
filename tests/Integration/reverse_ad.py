"""Cross-check one reverse sweep with forward products and finite differences."""
import argparse
import math
from pathlib import Path
import random
import tempfile

from differentiation import a, b, dual, point, v
from flow import create, trace
from service import Client, run
from specializations import stage

c = ["arg", 2]
s = ["local", 0]
k = ["local", 1]


def main(tools, root):
    db = root / "reverse.sqlite"
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    pair = {"record": {"p": "f64", "q": v}}
    loss = ["let", ["call", "$square", ["sub", a, b]],
            ["add", ["mul", s, s], ["div", s, b]]]
    dot = ["fold", 3, 3, 0.0, ["add", s, ["mul", ["at", a, k], ["at", b, k]]]]
    vjp = ["record", {"p": ["mul", a, b], "q": ["array", ["div", b, a], a, ["add", a, b]]}]
    branch = ["if", ["gt", a, 0.0], ["div", b, a], ["assert", ["ge", a, -2.0], ["mul", a, b]]]
    conditional = ["fold", 3, b, 0.0, ["add", s, ["div", 2.0, ["at", a, k]]]]
    x, y = ["field", a, "x"], ["field", a, "y"]
    with Client(mcp, db, *flags) as client:
        call = client.call
        assert {"mode": "reverse"} in call("describe", topic="differentiation")["requests"]
        ids = stage(call, [
            create("square", ["f64"], "f64", ["mul", a, a], effects=[]),
            create("loss", ["f64", "f64"], "f64", loss, effects=[]),
            create("mixed", [point], "f64", ["if", ["field", a, "z"], x, ["mul", x, y]], effects=[]),
            create("dot", [v, v], "f64", dot, effects=[]),
            create("network", ["f64", "f64"], pair, vjp, effects=[]),
            create("map", [v], v, ["map", "$square", a]),
            create("branch", ["f64", "f64"], "f64", branch, effects=[]),
            create("sequence", [v, "i64"], "f64", conditional, effects=[]),
            create("pick", [v, "i64"], "f64", ["at", a, b], effects=[]),
            create("change", [v, "i64", "f64"], v, ["put", a, b, c], effects=[]),
            create("strict", ["f64"], "f64", ["let", ["div", 1.0, a], 5.0], effects=[]),
            create("cast", ["f32", "f64"], "f64", ["mul", ["cast", "f64", a], b], effects=[]),
            create("dormant", ["f64", "f64"], "f64", a, effects=[]),
            create("discard", ["f64"], "f64", 7.0, effects=[]),
            create("effect", ["f64"], "f64", trace("x", a), effects=["output"]),
            create("cycle", ["f64"], "f64", ["call", "$cycle", a], effects=[]),
            create("passive", ["i64"], "f64", ["cast", "f64", a], effects=[]),
            create("large", ["f64"], "f64", ["fold", 65, 65, a, ["add", s, a]], effects=[]),
            create("round", ["f64"], "f64", ["cast", "f64", ["cast", "i64", a]], effects=[]),
            create("status", [point], point, ["with", a, "x", ["mul", x, y]], effects=[]),
        ])

        def derive(key, mode="reverse"):
            result = call("differentiate", id=ids[key], request={"mode": mode})
            if mode in ("reverse", "vjp"):
                assert result["tape"]["primal_slots"] > 0
                assert len(result["changes"]) in (0, 2)
            if result["changes"]:
                stage(call, result["changes"])
            return result

        def execute(key, *args):
            return call("execute", id=key, args=args)["result"]

        plan = derive("loss")
        assert len(plan["sources"]) == 2 and plan["tape"]["reverse_slots"] > 0
        reverse = plan["entry"]
        forward = derive("loss", "gradient")["entry"]
        rng = random.Random(389)
        rows = [[rng.uniform(-2.0, 2.0), rng.uniform(0.5, 2.0)] for _ in range(24)]
        computed = call("execute", id=reverse, inputs=rows)["results"]
        expected = call("execute", id=forward, inputs=rows)["results"]
        eps = 1e-5
        points = [[i + u, j + w] for i, j in rows
                  for u, w in [(eps, 0), (-eps, 0), (0, eps), (0, -eps)]]
        raw = call("execute", id=ids["loss"], inputs=points)["results"]
        for n, (got, want) in enumerate(zip(computed, expected)):
            assert got["value"] == want["value"]
            for arg in (0, 1):
                start = n * 4 + arg * 2
                estimate = (raw[start] - raw[start+1]) / (2 * eps)
                g = got[f"d{arg}"]
                assert math.isclose(g, want[f"d{arg}"], rel_tol=1e-12, abs_tol=1e-12)
                assert math.isclose(g, estimate, rel_tol=1e-7, abs_tol=1e-8), (g, estimate)

        # The two independent transforms must be adjoints even for a
        # multi-output product with repeated uses and a nonlinear division.
        jvp = derive("network", "jvp")["entry"]
        transpose = derive("network", "vjp")["entry"]
        seed = {"p": 2.0, "q": [0.5, -1.0, 3.0]}
        for i, j in rows[:8]:
            direction = (0.25, -0.5)
            forward_value = execute(jvp, dual(i, direction[0]), dual(j, direction[1]))
            backward = execute(transpose, i, j, seed)
            act = forward_value["p"]["tangent"] * seed["p"]
            act += sum(w["tangent"]*d for w, d in zip(forward_value["q"], seed["q"]))
            expected = backward["d0"] * direction[0] + backward["d1"] * direction[1]
            assert math.isclose(act, expected, rel_tol=1e-12, abs_tol=1e-12)
            assert backward["value"] == execute(ids["network"], i, j)

        left, right = [1.0, 2.0, 3.0], [4.0, -1.0, 5.0]
        assert execute(derive("dot")["entry"], left, right) == {"value": 17.0, "d0": right, "d1": left}
        assert execute(derive("map", "vjp")["entry"], left, right) == {
            "value": [1.0, 4.0, 9.0], "d0": [8.0, -4.0, 30.0]}
        assert execute(derive("mixed")["entry"], {"x": 4.0, "y": -3.0, "z": False}) == {
            "value": -12.0, "d0": {"x": -3.0, "y": 4.0}}
        active = derive("branch")["entry"]
        assert execute(active, 0.0, 5.0) == {"value": 0.0, "d0": 5.0, "d1": 0.0}
        assert execute(active, 2.0, 5.0) == {"value": 2.5, "d0": -1.25, "d1": 0.5}
        assert call("execute", id=active, args=[-3.0, 1.0], error=True)["error"] == "assertion"
        assert execute(derive("dormant")["entry"], 2.0, -1.0) == {"value": 2.0, "d0": 1.0, "d1": 0.0}
        assert execute(derive("discard")["entry"], 2.0) == {"value": 7.0, "d0": 0.0}
        assert execute(derive("cast")["entry"], 2.0, 3.0) == {"value": 6.0, "d0": 3.0, "d1": 2.0}

        assert call("execute", id=derive("strict")["entry"], args=[0.0], error=True)["error"] == "division"
        pick = derive("pick")["entry"]
        assert execute(pick, left, 1) == {"value": 2.0, "d0": [0.0, 1.0, 0.0]}
        change = derive("change", "vjp")["entry"]
        assert execute(change, left, 2, 9.0, right) == {
            "value": [1.0, 2.0, 9.0], "d0": [4.0, -1.0, 0.0], "d2": 5.0}
        sequence = derive("sequence")["entry"]
        assert execute(sequence, [2.0, 1.0, 0.0], 2) == {"value": 3.0, "d0": [-0.5, -2.0, 0.0]}
        assert execute(sequence, [0.0]*3, 0) == {"value": 0.0, "d0": [0.0]*3}
        for entry, args in [(pick, [left, -1]), (change, [left, 3, 0.0, right]),
                            (sequence, [left, 4]), (sequence, [left, -1])]:
            assert call("execute", id=entry, args=args, error=True)["error"] == "bounds"
        for key in ("effect", "cycle", "passive", "large", "round", "network", "status"):
            mode = "vjp" if key == "status" else "reverse"
            failed = call("differentiate", id=ids[key], request={"mode": mode}, error=True)
            assert failed["error"] == "differentiation", failed
        warm = derive("loss")
        assert not warm["changes"] and warm["artifact"] == plan["artifact"]
        assert not warm["stats"]["query_executions"]
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["square"], body=["add", a, a])
        assert call("execute", tx=tx, id=reverse, args=rows[0], error=True)["error"] == "differentiation"
        assert call("validate_translation", tx=tx, id=reverse, error=True)["error"] == "differentiation"
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("differentiate", id=ids["loss"], request={"mode": "reverse"})
        assert fresh["artifact"] == plan["artifact"] and not fresh["stats"]["query_reused"]
        assert client.call("execute", id=reverse, inputs=rows)["results"] == computed
    executable = root / "reverse-loss"
    run(root, cli, "build", db, "--root", reverse, "--exe", executable, "-O2")
    assert run(root, executable, "3.0", "2.0") == {"value": 1.5, "d0": 5.0, "d1": -5.25}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
