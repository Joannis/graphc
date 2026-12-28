"""Translate actual storage, cleanup and buffered call protocols on each CPU."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import a, b, create
from service import Client, run
from specializations import stage


def samples():
    from storage_proofs import body, local, n, view, memory
    from nested import row, rows, nums, update, groups, x
    put = ["mut", a, ["put", local, 0, 66]]
    blob = {"params": [view], "result": "bytes",
            "buffers": {"lifetime": "call", "inputs": [1024], "result": 1024}}
    window = ["slice", ["input_view"], a, b]
    make = ["record", {"label": ["move", a], "index": 42, "items": ["move", b]}]
    return [
        create("copy", [view], "bytes", body("bytes"), effects=memory),
        create("consumed", ["bytes"], "i64", n, effects=memory),
        create("release", [view], "i64", ["let", ["call", "$copy", a], ["length", local]],
               effects=memory),
        create("edit", ["bytes"], "bytes", ["let", put, ["move", a]], effects=memory),
        create("wrapper", ["bytes"], "bytes", ["call", "$edit", ["move", a]], effects=memory),
        create("points", [{"view":"string"}], "string", body("string"), effects=memory),
        create("values", [{"view":nums}], nums, body(nums), effects=memory),
        create("tryGrow", ["bytes"], "bytes", update(["try_push", x, 65]), effects=memory),
        create("utf", [], "string", ["text_literal", "λ🦔"], effects=memory),
        create("octets", [], "bytes", ["bytes_literal", "λ🦔"], effects=memory),
        create("either", [], "bytes", ["try_alloc", ["bytes_literal", "ab"],
               ["move", local], ["bytes_literal", ""]], effects=memory),
        create("swap", ["i64"], "bytes", ["fold", 4, a,
               ["bytes_literal", "a"], ["bytes_literal", "bc"]], effects=memory),
        create("decode", ["bytes"], "string", ["utf8", a], effects=memory),
        create("asciiText", [], "string",
               ["let", ["alloc", "string", 3],
                ["let", ["mut", local, ["push", local, 0]], ["move", ["local", 1]]]],
               effects=memory),
        create("make", ["string", nums], row, make, effects=memory),
        create("attempt", ["string", nums], "i64",
               ["try_alloc", make, ["memory_used"], ["memory_peak"]], effects=memory),
        create("sort", [rows], rows, update(["sort_by", x, "label"]), effects=memory),
        create("replace", [row, "string"], row,
               update(["put_field", x, "label", ["move", b]]), effects=memory),
        create("index", [row], "i64", ["field", a, "index"], effects=memory),
        create("lookup", [groups, {"view": "string"}], "bool", ["contains", a, b],
               effects=memory),
        create("window", ["i64", "i64"], "i64", ["emit_bytes", window],
               effects=["input", "memory", "output"]),
        create("blob", ["bytes"], "bytes", ["external", "demo.blob", ["borrow", a]],
               effects=memory, capabilities={"demo.blob": blob}),
        create("adapt", ["i64", "i64"], "bytes", ["external", "demo.blob", window],
               effects=["input", "memory"], capabilities={"demo.blob": blob}),
        create("middle", ["i64", "i64"], "i64",
               ["let", ["emit", 65], ["let", ["emit_bytes", window], ["emit", 66]]],
               effects=["input", "memory", "output"]),
        create("both", ["bytes"], "i64",
               ["add", ["emit_bytes", a], ["emit_bytes", a]], effects=["memory", "output"]),
        create("push", ["i64"], "bytes", ["fold", 4, a,
               ["alloc", "bytes", 4],
               ["let", ["mut", local, ["push", local, ["local", 2]]],
                ["move", ["local", 1]]]], effects=memory),
    ]


def main(tools, root):
    db = root / "memory.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    mode = {"stage": "backend"}
    targets = run(root, tools / "graphc", "version")["targets"]
    each = ["each", a, 0, ["add", ["local", 0], 1]]
    unbounded = create("each", ["bytes"], "i64", each, effects=["memory"])
    with Client(mcp, db, *flags) as agent:
        ids = stage(agent.call, samples() + [unbounded])
        scan = agent.call("validate_translation", id=ids["each"], request=mode)
        assert scan["status"] == "proven" and scan["induction"]["kind"] == "each"
        for request in [dict(candidate=ids["edit"]), dict(requires=["gt", ["length", a], 0])]:
            result = agent.call("validate_translation", id=ids["wrapper"], request=request)
            assert result["status"] == "unsupported", result

    for optimization in [[], ["-O2"]]:
        with Client(mcp, db, *flags, *optimization) as agent:
            for triple in targets:
                for key, node in ids.items():
                    q = agent.call("validate_translation", id=node, triple=triple, request=mode)
                    assert q["status"] == "proven" and q["machine_code_checked"], (key, q)
                    assert not q["runtime_checked"] and "memory" in q["effects"]
                    assert len(q["checks"]) == 2 and q["memory_commands"] > 0
                    if key in ("blob", "adapt"):
                        assert q["external_sites"] == 1 and not q["provider_checked"]
                    if key in ("consumed", "index", "decode"):
                        assert q["memory_commands"] == 2  # operation plus parameter release
                    if key == "release":
                        assert len(q["modules"]) == 2 and q["memory_commands"] == 5

    with Client(mcp, db, *flags) as agent:
        call = agent.call
        first = call("validate_translation", id=ids["wrapper"], request=mode)
        assert not first["stats"]["query_executions"]
        tx = call("begin")["tx"]
        call("mutate", id=ids["edit"], tx=tx, body=["let",
             ["mut", a, ["put", ["local", 0], 0, 90]], ["move", a]])
        update = call("validate_translation", id=ids["wrapper"], request=mode, tx=tx)
        assert update["status"] == "proven" and update["artifact"] != first["artifact"]
        assert update["stats"]["compilation_executions"] == 1
        call("commit", tx=tx)
        warm = call("validate_translation", id=ids["wrapper"], request=mode)
        assert not warm["stats"]["solver_checks"] and not warm["stats"]["query_executions"]
        assert update["artifact"] == warm["artifact"]
    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=ids["wrapper"], request=mode)
        assert fresh["artifact"] == warm["artifact"]
        assert fresh["stats"]["solver_checks"] and not fresh["stats"]["query_reused"]

    rules = [{"op": "graph.validate_translation", "id": ids[name], "request": mode}
             for name in ("wrapper", "middle", "both", "swap", "either", "blob", "push")]
    policy = root / "policy.json"
    policy.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": rules}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        verified = call("verify", verbose=True)
        assert len(verified["results"]) == len(rules)
        assert all(r["machine_code_checked"] and not r["runtime_checked"]
                   for r in verified["results"])

        def execute(key, *args, **kw):
            return call("execute", id=ids[key], args=list(args), **kw)

        assert execute("wrapper", {"hex":"4142"})["result"] == {"hex":"5a42"}
        assert execute("middle", 1, 3, input="01234")["output"]["data"] == "A123B"
        assert execute("both", {"hex":"41"})["output"]["data"] == "AA"
        assert execute("either", memory_bytes=49)["result"] == {"hex":""}
        assert execute("asciiText", memory_bytes=51)["result"] == "\0"
        assert execute("asciiText", memory_bytes=50, error=True)["error"] == "allocation"
        assert execute("swap", 4, memory_bytes=100)["memory"]["peak_bytes"] == 100
        assert execute("push", 4, memory_bytes=52)["result"] == {"hex":"00010203"}
        assert "error" in execute("swap", 4, memory_bytes=99, error=True)
        assert "error" in execute("middle", 3, 5, input="ABC", error=True)
        assert execute("blob", {"hex":"61"}, error=True)["error"] == "capability_denied"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
