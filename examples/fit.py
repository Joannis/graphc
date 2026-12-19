#!/usr/bin/env python3
"""Train a two-weight linear model in GraphC and reload its learning rate."""

import argparse
import json
from pathlib import Path
import tempfile

from agent import Client
from completion import function, node, pins, publish, run


SAMPLES = [{"x": [-1.0, 1.0], "y": -1.0}, {"x": [1.0, 1.0], "y": 3.0}]
SOLUTION = [2.0, 1.0]
A, B = ["arg", 0], ["arg", 1]
STATE, INDEX = ["local", 0], ["local", 1]


def squared_error():
    p, n = {"$param": "P"}, {"$param": "N"}
    vector = {"array": p, "length": n}
    product = ["mul", ["at", A, INDEX], ["at", B, INDEX]]
    dot = ["fold", n, n, ["literal", p, 0.0], ["add", STATE, product]]
    square = ["lambda", ["error"], ["mul", ["ref", "error"], ["ref", "error"]]]
    return node("loss", "operation", {
        "format": "graphc.template/1", "version": 1,
        "parameters": {"N": {"kind": "dimension", "min": 1, "max": 8},
                       "P": {"kind": "precision", "one_of": ["f32", "f64"]}},
        "definition": {"interface": {"params": [vector, vector, p], "result": p},
                       "effects": [], "body": ["apply", square, ["sub", dot, ["arg", 2]]]}})


def update(gradient, precision, rate):
    # The outer let keeps one primal and gradient evaluation. Inside the
    # fold the accumulator and index occupy slots 0 and 1, shifting it to 2.
    prediction = ["call", gradient, ["field", A, "x"], B, ["field", A, "y"]]
    derivative = ["at", ["field", ["local", 2], "d1"], INDEX]
    delta = ["mul", ["literal", precision, rate], derivative]
    changed = ["put", STATE, INDEX, ["sub", ["at", B, INDEX], delta]]
    return ["let", prediction,
            ["record", {"state": ["fold", 2, 2, B, changed], "action": ["field", STATE, "value"]}]]


def fit(tools, root, precision, metal, browser):
    db = root / "training.sqlite"
    mcp = tools / "graph-mcp"
    bindings = {"N": 2, "P": precision}
    vec = {"array": precision, "length": 2}
    event = {"record": {"x": vec, "y": precision}}
    result = {"record": {"action": precision, "state": vec}}
    with Client(mcp, db, "--allow-spec-changes", "--timeout-ms", "15000") as agent:
        call = agent.call
        loss = publish(call, [squared_error()])["loss"]
        model = call("instantiate", id=loss, bindings=bindings)
        assert model["status"] == "checked"
        publish(call, model["changes"])
        reverse = call("differentiate", id=model["entry"], request={"mode": "reverse"})
        derivative = reverse["entry"]
        publish(call, reverse["changes"])
        # A correctly fitted point stays fixed under both learning rates.
        test = {"op": "graph.add_test", "args": {"subject": "$step", "args": [SAMPLES[1], SOLUTION],
                "expected": {"state": SOLUTION, "action": 0.0}}}
        step = publish(call, [
            function("step", [event, vec], result, update(derivative, precision, 0.125)), test])["step"]
        active = call("live_start", id=step, state=[0.0, 0.0])
        history, replay = [], []
        for epoch in range(3):
            if epoch == 1:
                assert active["state"] == [1.0, 0.5]
                publish(call, [{"op": "graph.mutate", "args": {"id": step,
                                "body": update(derivative, precision, 0.25)}}])
                preview = call("reload", **pins(active), preview=True)
                active = call("reload", **pins(active), if_review=preview["review"])
                assert active["generation"] == 2 and active["state"] == [1.0, 0.5]
            for sample in SAMPLES:
                if epoch:
                    replay.append([sample, active["state"]])
                active = call("live_step", **pins(active), event=sample)
                history.append({"state": active["state"], "action": active["action"]})
        call("live_stop", **pins(active))
        assert [x["action"] for x in history] == [1.0, 9.0, 0.25, 2.25, 0.0, 0.0]
        assert history[-1]["state"] == SOLUTION
        # These are independent input snapshots of the sequential training
        # process. A batch cannot implicitly pass state from lane to lane.
        checked = call("execute", id=step, inputs=replay, device="metal_checked" if metal else "cpu")
        assert checked["results"] == history[2:]
        warm = call("differentiate", id=model["entry"], request={"mode": "reverse"})
        assert not warm["changes"] and warm["stats"]["query_executions"] == 0
        assert warm["artifact"] == reverse["artifact"]
        answer = {"entry": step, "precision": precision, "derivative": derivative,
                  "loss": [x["action"] for x in history], "weights": history[-1]["state"],
                  "batches": replay, "expected": history[2:]}
        if metal:
            assert checked["accelerator"]["cpu_compared"]
            answer["device"] = checked["accelerator"]["device"]
    with Client(mcp, db, "--no-cache") as agent:
        fresh = agent.call("execute", id=step, inputs=replay)
        assert not fresh["stats"]["query_reused"] and fresh["results"] == checked["results"]
        assert fresh["resolutions"] == checked["resolutions"]
    if browser:
        bundle = run(tools / "graphc", "build", db, "--root", step, "--" + browser, root / "browser")
        answer["browser"] = bundle["browser"]
        answer["artifact"] = bundle["artifact"]
    return answer


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--precision", choices=["f32", "f64"], default="f32")
    parser.add_argument("--metal", action="store_true", help="check the final update on Metal")
    parser.add_argument("--browser", choices=["webgpu", "wasm"])
    parser.add_argument("--output", type=Path, help="new directory for the store and browser build")
    args = parser.parse_args()
    if args.browser and not args.output:
        parser.error("--browser requires --output")
    if args.precision != "f32" and (args.metal or args.browser == "webgpu"):
        parser.error("these GPU backends require f32")
    if args.output:
        args.output.mkdir()
        report = fit(args.bin.resolve(), args.output.resolve(), args.precision, args.metal, args.browser)
    else:
        with tempfile.TemporaryDirectory() as work:
            report = fit(args.bin.resolve(), Path(work), args.precision, args.metal, None)
    print(json.dumps(report, indent=2))
