"""Named algebraic values across flow, worker, proof, sampling and native frames."""

import argparse
import json
import random
import subprocess
import tempfile
from pathlib import Path

from flow import create
from service import Client, run

a, b = ["arg", 0], ["arg", 1]
tree = {"variant": {"leaf": {"n": "i64"}, "pair": {"left": "self", "right": "self"}}, "capacity": 7}
shared = {"ref": "$Tree"}
option = {"variant": {"empty": {}, "some": {"ok": "bool", "n": "i64"}, "other": {"n": "f32"}}}


def leaf(n):
    return {"leaf": {"n": n}}


def pair(x, y):
    # Test the input adapter's reordering.
    return {"pair": {"right": y, "left": x}}


def children(x, y):
    return ["variant", shared, "pair", {"left": x, "right": y}]


def label(name, kind, payload):
    return {"op": "graph.create", "args": {"kind": kind, "id": "$" + name, "payload": payload}}


def payload(key):
    return ["payload", "v", key]


def select(arms, source=a):
    return ["match", source, {"variant": "v"}, arms]


def main(tools, root, cc):
    db = root / "variants.sqlite"
    cli = tools / "graphc"
    limits = ["--timeout-ms", "30000", "--solver-rlimit", "30000000", "--solver-ms", "20000"]
    with Client(tools / "graph-mcp", db, "--allow-spec-changes", *limits) as agent:
        call = agent.call
        sample = call("describe", topic="types")["variant"]
        assert sample["type"] == tree
        n, left, right = map(payload, ("n", "left", "right"))
        x = pair(leaf(9), pair(leaf(-2), leaf(35)))
        count = ["add", ["call", "$sum", left], ["call", "$sum", right]]
        pick = ["if", payload("ok"), n, 0]
        arms = {"empty": 1, "other": 2, "some": pick}
        swap = select({"leaf": ["variant", shared, "leaf", {"n": n}], "pair": children(right, left)})
        prop = [
            "if", ["is_case", a, "pair"],
            ["eq", ["case_field", ["result"], "pair", "left"], ["case_field", a, "pair", "right"]],
            ["eq", ["result"], a],
        ]
        changes = [
            label("Tree", "type", {"format": "graphc.type/1", "layout": tree}),
            create("sum", [shared], "i64", select({"leaf": n, "pair": count})),
            create("swap", [shared], shared, swap),
            create("build", [shared, shared], shared, children(a, b), effects=[]),
            create("leaf", [shared], "i64", ["case_field", a, "leaf", "n"], effects=[]),
            create("once", [option], "i64", select(arms, ["let", ["emit", 65], a])),
            create("example", [tree], "i64", sample["match"]),
            create("wrap", ["bool", "i64"], option,
                   ["variant", option, "some", {"ok": a, "n": b}], effects=[]),
            label("proof", "contract", {"subject": "$swap", "contract": {
                "requires": True, "ensures": prop, "assumptions": []}}),
            {"op": "graph.add_test", "args": {"subject": "$sum", "args": [x], "expected": 42}},
        ]
        tx = call("begin")["tx"]
        plan = call("preview", tx=tx, changes=changes)
        ids = plan["refs"]
        call("stage_review", tx=tx, review=plan["review"])
        call("add_test", tx=tx, subject=ids["swap"], suite="property", cases=40,
             seed=15, predicate=prop)
        committed = call("commit", tx=tx)
        assert committed["stats"]["test_cases"] == 41 and committed["stats"]["solver_checks"] > 0
        assert call("execute", id=ids["example"], args=[sample["value"]])["result"] == 42
        assert call("execute", id=ids["wrap"], args=[True, 7])["result"] == {"some": {"ok": True, "n": 7}}
        for value, expected in [({"empty": {}}, 1), ({"other": {"n": 3.5}}, 2),
                                ({"some": {"ok": True, "n": 8}}, 8)]:
            response = call("execute", id=ids["once"], args=[value])
            assert response["output"]["data"] == "A" and response["result"] == expected
        bad = call("execute", id=ids["build"], args=[x, x], error=True)
        assert bad["error"] == "capacity", bad
        bad = call("execute", id=ids["leaf"], args=[x], error=True)
        assert bad["error"] == "variant", bad
        for malformed in (pair(x, x), {"empty": {}}, {"pair": {}}, {"leaf": {"n": False}},
                          {"leaf": {"n": 5}, "pair": {}}):
            assert call("execute", id=ids["sum"], args=[malformed], error=True)["error"] == "type"
        # Losing an arm or changing the payload must fail before staging.
        for invalid in [select({"leaf": n}), select({"pair": 0, "leaf": 1, "extra": 0}),
                        select({"leaf": left, "pair": 1}), ["case_index", a, ["pair", "leaf"]],
                        ["case_field", a, "leaf", "wrong"]]:
            failed = call("preview", changes=[create("bad", [tree], "i64", invalid, effects=[])],
                          error=True)
            assert failed["error"] in ("type", "flow"), failed
        for t in ({"variant": {}}, {"variant": {"bad": {"x": "self"}}, "capacity": 3},
                  {**tree, "capacity": 100}, {**tree, "capacity": 2}, {"variant": tree["variant"]},
                  {"variant": {"bad": {"x": "bytes"}}}, {"variant": {"ok": {}}, "capacity": 0}):
            call("preview", changes=[create("bad", [t], "i64", 0, effects=[])], error=True)
        # Replacing a shared declaration invalidates an unchanged match witness.
        changed = {**tree, "variant": {**tree["variant"], "extra": {}}}
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["Tree"], payload={"format": "graphc.type/1", "layout": changed})
        failure = call("commit", tx=tx, error=True)
        assert any(d["error"] == "type" and "match" in d["message"]
                   for d in failure["diagnostics"]), failure
        call("abort", tx=tx)

        rng = random.Random(7)

        def random_tree(leaves):
            if leaves == 1:
                return leaf(rng.randint(-4000, 4000))
            split = rng.randrange(1, leaves)
            return pair(random_tree(split), random_tree(leaves - split))

        cases = [random_tree(rng.randint(1, 4)) for _ in range(32)]
        expected = [v if "leaf" in v else pair(v["pair"]["right"], v["pair"]["left"]) for v in cases]
        batch = call("execute", id=ids["swap"], inputs=[[v] for v in cases])
        assert batch["results"] == expected, batch
    warm = run(root, cli, "verify", db, "--verbose", *limits)
    fresh = run(root, cli, "verify", db, "--verbose", "--no-cache", *limits)
    assert warm["results"] == fresh["results"]
    assert {item["status"] for item in fresh["results"]} == {"passed", "proven"}
    assert warm["stats"]["query_executions"] == 0 and fresh["stats"]["query_reused"] == 0, (warm["stats"], fresh["stats"])
    binary = root / "swap"
    run(root, cli, "build", db, *limits, "-O2", "--root", ids["swap"], "--exe", binary)
    for value, want in zip(cases, expected):
        assert run(root, binary, json.dumps(value)) == want
    out = root / "c-output"
    run(root, cli, "build", db, *limits, "--root", ids["swap"], "--out", out)
    header, unit = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    source = out / "tree.c"
    source.write_text(f"""#include "graphc.h"
int main(int argc, char **argv) {{
  (void)argv;
  {unit["c_params"][0]} tree = {{0}};
  tree.nodes[0].tag = 1;
  tree.nodes[0].span = 3;
  tree.nodes[1].span = argc == 1 ? 1 : 7;
  tree.nodes[2].span = 1;
  tree.nodes[1].as_leaf.f_n = 5;
  tree.nodes[2].as_leaf.f_n = 42;
  {unit["c_result"]} answer = {unit["c_function"]}(tree);
  return answer.nodes[1].as_leaf.f_n == 42 && answer.nodes[2].as_leaf.f_n == 5 ? 0 : 1;
}}
""")
    test = out / "tree"
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", source,
                    out / header["guards"], out / unit["file"], "-o", test], check=True, timeout=30)
    subprocess.run([test], timeout=5, check=True)
    bad_tree = subprocess.run([test, "invalid"], capture_output=True, timeout=5)
    assert bad_tree.returncode and b"variant" in bad_tree.stderr, bad_tree
    for bad in [json.dumps(pair(x, x)), '{"leaf":{"n":0,"n":1}}', '{"pair":{"left":null}}']:
        fail = subprocess.run([binary, bad], capture_output=True, timeout=5)
        assert fail.returncode == 1 and not fail.stdout and json.loads(fail.stderr)["error"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.cc)
