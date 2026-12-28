"""Shape specialization, exact tiling, deterministic contraction and reviewed placement."""
import argparse
import json
from copy import deepcopy
from pathlib import Path
import random
import sys
import tempfile

from flow import create, a, b
from live import edit
from service import Client, run
from specializations import stage

def tensor(name, inputs, steps, outputs):
    payload = {"format": "graphc.tensor/1", "inputs": [{"type": t, "shape": s} for t, s in inputs],
               "steps": steps, "outputs": outputs}
    return {"op": "graph.create", "args": {"id": "$" + name, "kind": "environment",
                                           "name": name, "payload": payload}}


def arg(shape, *values):
    return {"shape": shape, "values": list(values)}


def binary(name, op, kind="i32"):
    return create(name, [kind] * 2, kind, [op, a, b], effects=[])


def step(op, *args, **fields):
    return {"op": op, "args": list(args), **fields}


def invalid(call):
    tx = call("begin")["tx"]
    for shape in [[-1], [0], [1] * 7, [32769, 2], [65536] * 6, ["bad name"], [True]]:
        bad = tensor("bad", [("bool", shape)], [step("reshape", 0, shape=[])], [1])
        call("preview", tx=tx, changes=[bad], error=True)
    for operation in (step("reshape", 0, shape=[5]), step("reshape", 0, shape=["Q"]),
                      step("transpose", 0, axes=[1, 1]), step("transpose", 0, axes=[1]),
                      step("transpose", 1, axes=[1, 0]), step("broadcast", 0, shape=[3, 3]),
                      step("map", 0, kernel="$f"), step("map", 0, 0, kernel="$f", unused=1),
                      step("reduce", 0, kernel="$f", order="any", axis=0),
                      step("reduce", 0, kernel="$f", order="left", axis=2),
                      step("matmul", 0, 0, kernel="$f", product="$f", order="tree")):
        bad = tensor("bad", [("i32", [2, 3])], [operation], [1])
        call("preview", tx=tx, changes=[binary("f", "add"), bad], error=True)
    for f in (binary("f", "sub", "i64"), create("f", ["i32"] * 2, "i32", a, effects=["input"])):
        bad = tensor("bad", [("i32", [1])], [step("map", 0, 0, kernel="$f")], [1])
        call("preview", tx=tx, changes=[f, bad], error=True)
    call("abort", tx=tx)


def main(tools, root, require_gpu):
    mcp, db = tools / "graph-mcp", root / "tensors.sqlite"
    flags = ["--timeout-ms", "20000"]
    with Client(mcp, db, "--allow-spec-changes", *flags) as client:
        call = client.call
        demo = call("describe", topic="tensor")
        assert demo["format"] == "graphc.tensor/1"
        invalid(call)
        refs = stage(call, demo["changes"])
        dense = refs["dense"]
        shapes, args = demo["shapes"], demo["args"]
        call("tensor_plan", id=dense, error=True)
        for sizes in [[], [[2, 3], [4, 2], [2]], [[2, 3], [3, 2], [1]],
                      [[3, 1024], [1024, 64], [64]], [[256, 1], [1, 256], [256]],
                      [[256, 256], [256, 256], [256]]]:
            call("tensor_plan", id=dense, shapes=sizes, error=True)
        plan = call("tensor_plan", id=dense, shapes=shapes)
        assert plan["bindings"] == dict(M=2, K=3, N=2)
        assert plan["devices"] == ["cpu", "cpu"]
        assert plan["layout"]["steps"][0]["strides"] == [[3, 0, 1], [0, 1, 2]]
        assert plan["layout"]["steps"][1]["strides"] == [[0, 1], [2, 1]]
        pin = plan["plan"]
        why = call("explain", id=dense, request={"shapes": shapes})
        assert why["cache_status"] == "current" and why["query"] == "tensor_layout"
        assert why["output"] == plan["manifest"]["layout"] and not why["stats"]["query_executions"]
        call("explain", id=dense, request={"type": "x"}, error=True)
        for key in ["type", "shape", "values", "unknown"]:
            bad = deepcopy(args)
            bad[0][key] = {"type": "f64", "shape": [3, 2], "values": [], "unknown": 1}[key]
            call("execute", id=dense, args=bad, error=True)
        for extra in [dict(live=True), dict(inputs=[args]), dict(input="hi"),
                      dict(device="auto", devices=["cpu", "cpu"]), dict(devices=["cpu"]),
                      dict(device="other"), dict(devices=["cpu", "host"])]:
            call("execute", id=dense, args=args, error=True, **extra)
        call("execute", id=refs["sum"], args=[1, 2], if_plan=pin, error=True)
        tx = call("begin")["tx"]
        call("execute", id=dense, args=args, tx=tx, error=True)
        call("abort", tx=tx)
        saved = call("execute", id=dense, args=args, if_plan=pin)
        cli = [tools / "graphc", "run", db, "--root", dense, *flags, "--device", "cpu"]
        cli_args = ["--", *(json.dumps(arg) for arg in args)]
        assert run(root, *cli, "--if-plan", pin, *cli_args)["results"] == saved["results"]
        run(root, *cli, "--if-plan", "0"*64, *cli_args, error="stale_plan")
        run(root, *cli, "--shapes", "[]", *cli_args, error="usage")
        assert saved["results"] == [dict(type="f32", shape=[2, 2], values=demo["expected"])]
        assert saved["executed_calls"] == 24 and saved["executed_grids"] == 4
        assert saved["stats"]["jit_links"] == 4 and saved["cpu_compared"] == 0
        assert saved["stats"]["compilation_executions"] == 0
        assert call("tensor_plan", id=dense, shapes=shapes, device="auto")["plan"] == pin
        assert call("execute", id=dense, args=args, if_plan="0"*64, error=True)["error"] == "stale_plan"

        reduce = lambda order: step("reduce", 0, kernel="$sub", axis=1, order=order)
        batch = step("matmul", 0, 1, kernel="$add", product="$mul", order="tree")
        ids = stage(call, [
            binary("div", "div"), binary("sub", "sub"), binary("add", "add"), binary("mul", "mul"),
            create("lt", ["i32", "i32"], "bool", ["lt", a, b], effects=[]),
            tensor("shared", [("i32", [4])], [
                step("map", 0, 0, kernel="$add"), step("map", 1, 1, kernel="$mul"),
                step("map", 2, 1, kernel="$sub"), step("map", 3, 0, kernel="$add")], [1, 4]),
            tensor("tag", [("i32", ["X", 1]), ("i32", [2])], [
                step("map", 0, 1, kernel="$lt"), step("transpose", 2, axes=[1, 0]),
                step("reshape", 3, shape=[1, 2, "X"]), step("broadcast", 4, shape=[2, 2, "X"])], [5]),
            tensor("fold", [("i32", ["N", "K", 1])], [reduce("left"), reduce("tree")], [1, 2]),
            tensor("batch", [("i32", ["B", 1, "M", "K"]), ("i32", ["L", "K", "N"])],
                   [batch, step("reduce", 2, kernel="$add", axis=1, order="tree")], [2, 3]),
            tensor("grid", [("i32", ["N"]), ("i32", [])],
                   [step("map", 1, 0, kernel="$div")], [2]),
            tensor("large", [("i32", ["N"]), ("i32", [])],
                   [step("map", 1, 0, kernel="$add")], [2]),
            tensor("scalar", [("f32", [1])], [step("reshape", 0, shape=[])], [1])])
        assert call("tensor_plan", id=dense, shapes=shapes)["plan"] == pin
        single = call("execute", id=ids["scalar"], args=[arg([1], 16777217)])
        assert single["results"] == [dict(type="f32", shape=[], values=[16777216])]
        assert single["executed_grids"] == 0
        call("tensor_plan", id=ids["scalar"], devices=["metal"], error=True)
        shared = call("execute", id=ids["shared"], args=[arg([4], 1, 2, 3, 4)])
        assert [x["values"] for x in shared["results"]] == [[2, 4, 6, 8], [3, 14, 33, 60]]
        assert shared["executed_calls"] == 16 and shared["executed_grids"] == 4
        tags = call("execute", id=ids["tag"], args=[arg([3, 1], 0, 3, 6), arg([2], 2, 4)])
        assert tags["devices"] == ["cpu", "host", "host", "host"]
        assert tags["results"] == [dict(type="bool", shape=[2, 2, 3],
                                       values=[True, False, False, True, True, False] * 2)]
        fold = call("execute", id=ids["fold"], args=[arg([2, 5, 1], *range(1, 11))])
        assert [x["values"] for x in fold["results"]] == [[-13, -28], [-5, -10]]
        assert fold["executed_grids"] == 7
        call("tensor_plan", id=ids["fold"], shapes=[[1, 258, 1]], error=True)
        one = call("execute", id=ids["fold"], args=[arg([1, 1, 1], 8)])
        assert one["executed_calls"] == one["executed_grids"] == 0

        rng = random.Random(415)
        for inner in [1, 3, 6]:
            left = [rng.randrange(-5, 6) for _ in range(2*3*inner)]
            right = [rng.randrange(-5, 6) for _ in range(3*inner*4)]
            tensors = [arg([2, 1, 3, inner], *left), arg([3, inner, 4], *right)]
            def cell(i, j, m, n):
                return sum(left[(3*i+m)*inner+k]*right[(j*inner+k)*4+n] for k in range(inner))
            full = [cell(i, j, m, n) for i in range(2) for j in range(3)
                    for m in range(3) for n in range(4)]
            total = [sum(cell(i, j, m, n) for j in range(3)) for i in range(2)
                     for m in range(3) for n in range(4)]
            out = call("execute", id=ids["batch"], args=tensors)
            assert out["results"] == [dict(type="i32", shape=[2, 3, 3, 4], values=full),
                                      dict(type="i32", shape=[2, 3, 4], values=total)]
        row = [arg([8196], *([1] * 8195 + [0])), arg([], 42)]
        fail = call("execute", id=ids["grid"], args=row, error=True)
        assert fail["error"] == "division" and fail["node"] == ids["div"]
        assert fail["case"] == 8195 and fail["location"]["operation"] == "div"
        assert "results" not in fail
        assert call("tensor_plan", id=ids["grid"], device="auto",
                    shapes=[[8196], []])["devices"] == ["cpu"]
        call("tensor_plan", id=ids["grid"], device="metal_checked", shapes=[[2], []], error=True)
        # Compare actual work for independent rows against one padded dispatch.
        sizes = [1, 4, 16, 64]
        def mapped(n):
            return call("execute", id=ids["large"], args=[arg([n], *range(n)), arg([], 1)])

        rows = [mapped(n) for n in sizes]
        padded = call("execute", id=ids["large"], args=[
            arg([256], *(i for n in sizes for i in list(range(n)) + [0] * (64 - n))), arg([], 1)])
        for i, (n, result) in enumerate(zip(sizes, rows)):
            assert result["results"][0]["values"] == padded["results"][0]["values"][64*i:64*i+n]
        assert sum(r["executed_calls"] for r in rows) == 85 and padded["executed_calls"] == 256
        assert sum(r["executed_grids"] for r in rows) == 4 and padded["executed_grids"] == 1

        tiled = call("execute", id=ids["large"], args=row)
        assert tiled["executed_grids"] == 2 and tiled["results"][0]["values"] == [43]*8195+[42]
        if sys.platform == "darwin" or require_gpu:
            mixed = ["metal_checked", "cpu"]
            placement = call("tensor_plan", id=dense, shapes=shapes, devices=mixed)
            assert placement["plan"] != pin and len(placement["manifest"]["shaders"]) == 2
            call("execute", id=dense, args=args, devices=mixed, if_plan=pin, error=True)
            out = call("execute", id=dense, args=args, devices=mixed, if_plan=placement["plan"])
            assert out["results"] == saved["results"] and out["cpu_compared"] == 20
            out = call("execute", id=ids["large"], args=row, device="auto")
            assert out["cpu_compared"] == 8196 and out["results"] == tiled["results"]
            assert out["devices"] == ["metal_checked"] and out["hardware"]
            print("Checked Metal", out["hardware"], out["cpu_compared"], "lanes")

        edit(call, refs["sum"], ["sub", a, b])
        current = call("tensor_plan", id=dense, shapes=shapes, verbose=True)
        assert current["layout"] == plan["layout"] and current["plan"] != pin
        assert current["stats"]["queries"]["tensor_layout"]["reused"] == 1
        assert call("execute", id=dense, args=args, if_plan=pin, error=True)["error"] == "stale_plan"
        past = call("execute", id=dense, args=args, snapshot=plan["commit"], if_plan=pin)
        assert past["results"] == saved["results"]
        warm = call("execute", id=dense, args=args, if_plan=current["plan"])
        assert warm["results"][0]["values"] == [3, 7, 3, 13]
    with Client(mcp, db, "--no-cache", *flags) as client:
        fresh = client.call("execute", id=dense, args=args, if_plan=current["plan"])
        assert fresh["results"] == warm["results"] and fresh["stats"]["jit_links"] == 4
        assert fresh["stats"]["compilation_executions"] > 0
    with Client(mcp, db, "--policy", "tested") as strict:
        denied = strict.call("execute", id=dense, args=args, error=True)
        assert denied["status"] == "rejected" and not denied["results"] and not denied["stats"]["jit_links"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--require-gpu", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.require_gpu)
