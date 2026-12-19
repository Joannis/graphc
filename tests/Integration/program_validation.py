"""Audit independent CPU entries, explanation pages and scoped build policy."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import a, create
from service import Client
from specializations import stage
from task_validation import samples


def main(tools, root):
    db = root / "program.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--solver-ms", "12000"]
    mode = {"stage": "program"}
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        assert "program" in call("describe", topic="translation")["stages"]
        ids = stage(call, samples() + [
            create("total", ["i64"], "i64", ["add", ["call", "$scale", a],
                   ["call", "$offset", a]], effects=[]),
            create("scan", ["bytes"], "i64", ["each", a, 0,
                   ["call", "$offset", ["local", 0]]], effects=["memory"]),
            create("nested", ["bytes"], "i64", ["each", a, 0,
                   ["each", a, ["local", 0], ["call", "$offset", ["local", 0]]]],
                   effects=["memory"]),
        ])

        def check(name, **options):
            return call("validate_translation", id=ids[name], request=mode, **options)

        first = check("total", limit=1)
        assert first["status"] == "proven" and first["machine_code_checked"]
        assert first["coverage"] == {"functions": 3, "proven": 3, "unresolved": 0}
        assert first["next"] == 1 and "modules" not in first
        rest = check("total", offset=first["next"], verbose=True)
        assert "next" not in rest and len(rest["items"]) == 2 and len(rest["modules"]) == 3
        assert rest["artifact"] == first["artifact"] and not rest["stats"]["query_executions"]
        all_rows = first["items"] + rest["items"]
        for item in all_rows:
            q = call("validate_translation", id=item["id"], request={"stage": "backend"})
            assert q["status"] == item["status"] and q["artifact"] == item["evidence"]
        groups = check("twice")
        assert groups["coverage"]["functions"] == 3 and not groups["scheduler_checked"]
        assert groups["checked_wrappers"] == 2 and groups["task_group"]["channels"] == 2

        assert check("scan")["coverage"] == {"functions": 2, "proven": 2, "unresolved": 0}
        pending = check("nested", limit=1)
        assert pending["status"] == "unsupported" and not pending["machine_code_checked"]
        assert pending["items"][0]["id"] == ids["nested"] and pending["next"] == 1
        assert pending["coverage"] == {"functions": 2, "proven": 1, "unresolved": 1}
        assert "loop" in pending["gaps"][0]["reason"]
        assert check("nested", offset=1)["items"][0]["id"] == ids["offset"]
        for request in [dict(mode, requires=True), dict(mode, candidate=ids["scale"])]:
            assert call("validate_translation", id=ids["total"], request=request,
                        error=True)["error"] == "field"

        tx = call("begin")["tx"]
        call("mutate", id=ids["check"], tx=tx, body=["ok", "i64", 0])
        unrelated = check("total", tx=tx)
        assert unrelated["artifact"] == first["artifact"] and not unrelated["stats"]["solver_checks"]
        call("mutate", id=ids["scale"], tx=tx, body=["mul", a, 5])
        updated = check("total", tx=tx)
        assert updated["artifact"] != first["artifact"] and updated["status"] == "proven"
        assert updated["stats"]["compilation_executions"] == 1
        changed = {a["id"] for a, b in zip(all_rows, updated["items"]) if a != b}
        assert changed == {ids["total"], ids["scale"]}
        call("commit", tx=tx)
        warm = check("total")
        assert warm["artifact"] == updated["artifact"] and not warm["stats"]["solver_checks"]

    with Client(mcp, db, *flags, "--no-cache") as agent:
        fresh = agent.call("validate_translation", id=ids["total"], request=mode)
        assert fresh["artifact"] == warm["artifact"] and fresh["items"] == warm["items"]
        assert fresh["stats"]["solver_checks"] and not fresh["stats"]["query_reused"]
    with Client(mcp, db, "--solver-rlimit", "1") as agent:
        gap = agent.call("validate_translation", id=ids["total"], request=mode)
        assert gap["status"] == "unknown" and not gap["reusable"] and not gap["machine_code_checked"]

    def policy(name):
        path = root / (name + ".json")
        rule = {"op": "graph.validate_translation", "id": ids[name], "request": mode}
        path.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": [rule]}))
        return ["--policy-file", path]

    with Client(mcp, db, *flags, *policy("total")) as agent:
        result, = agent.call("verify", verbose=True)["results"]
        assert result["coverage"] == warm["coverage"] and result["checked_units"] == 3
        assert agent.call("execute", id=ids["total"], args=[7])["result"] == 44
    with Client(mcp, db, *flags, *policy("nested")) as agent:
        report = agent.call("verify", verbose=True, error=True)
        assert not report["ok"] and report["diagnostics"][0]["coverage"]["unresolved"] == 1
        denied = agent.call("compile", id=ids["nested"], error=True)
        assert denied["status"] == "rejected" and "items" not in denied


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
