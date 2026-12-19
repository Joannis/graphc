#!/usr/bin/env python3
"""Compose a checked score query and pass completed rows to a proved parallel margin."""

import argparse
import json
import shutil
import sqlite3
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SQL = "SELECT n FROM score WHERE k=?1"
NAMES = ("open", "prepare", "bind_int", "step", "column_int", "finalize", "close")
OPS = ["sqlite." + name for name in NAMES]
# A second step must report DONE to establish that there was exactly one row.
TRACE = [*OPS[:5], "sqlite.step", *OPS[5:]]
GRANTS = {op: TRACE.count(op) for op in OPS}


def read(path):
    return json.loads(path.read_text())


def write(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n")


def copy_margin(directory):
    directory.mkdir(exist_ok=True)
    for name in ("package", "graphc.app", "graph", "contracts", "tests"):
        shutil.copyfile(
            ROOT / "examples/rally_margin" / (name + ".json"), directory / (name + ".json")
        )


def request(packages):
    # Reuse the reviewed protocol rules for the operations this query needs.
    ops = read(packages / "demo/graphc.app.json")["obligations"]["operations"]
    db = ["step", 0]
    return {
        "external": "native",
        "trust_external": True,
        "params": ["i64"],
        "output": {"ok": "i64", "error": "i64"},
        "evidence": ["unit"],
        "recovery": {"format": "graphc.obligations/1", "operations": {k: ops[k] for k in OPS}},
        "steps": [
            {
                "args": [],
                "output": {"record": {"generation": "u64", "nonce": "u64"}},
                "defer": {"capability": "db.sqlite.close", "error": -2},
            },
            {
                "capability": "db.sqlite.query_int_by",
                "args": [db, ["literal", {"string": 56}, SQL], ["arg", 0]],
            },
        ],
    }


def fixtures(packages, entry):
    native = read(packages / "db.sqlite/package.json")["native"]
    caps = {k: native["operations"][k]["interface"] for k in OPS}
    ticket = {"generation": 1, "nonce": 59}
    args = [[], [ticket, SQL], [ticket, 1, 1], [ticket], [ticket, 0], [ticket], [ticket], [ticket]]
    # None omits a call entirely. The transcript must finish the statement
    # and close the handle even if an earlier operation has failed.
    for values, expected in (
        ([ticket, 0, 0, 100, {"ok": 8}, 101, 0, True], {"ok": 8}),
        ([ticket, 0, 0, 100, {"ok": 0}, 101, 0, True], {"ok": 0}),
        ([ticket, 1, None, None, None, None, 21, False], {"error": 1}),
        ([ticket, 0, 25, None, None, None, 0, True], {"error": 25}),
        ([ticket, 0, 0, 101, None, None, 0, True], {"error": 101}),
        ([ticket, 0, 0, 100, {"error": 20}, None, 5, False], {"error": 20}),
        ([ticket, 0, 0, 100, {"ok": 8}, 100, 0, True], {"error": -1}),
        ([ticket, 0, 0, 100, {"ok": 8}, 10, 0, True], {"error": 10}),
        ([ticket, 0, 0, 100, {"ok": 8}, 101, 5, False], {"error": 5}),
        ([ticket, 0, 0, 100, {"ok": 8}, 101, 0, False], {"error": -2}),
    ):
        assert len(values) == len(args) == len(TRACE)
        calls = [
            {"case": 0, "name": op, "args": params, "result": value}
            for op, params, value in zip(TRACE, args, values)
            if value is not None
        ]
        replay = {"format": "graphc.replay/1", "capabilities": caps, "calls": calls}
        yield {
            "op": "graph.add_test",
            "args": {
                "subject": entry,
                "args": [1],
                "replay": replay,
                "expected": expected,
            },
        }


def run(work, cli, packages, sources, live):
    def graph(*args, data=None):
        proc = subprocess.run(
            [cli, *args],
            cwd=work,
            input=json.dumps(data) if data else None,
            capture_output=True,
            text=True,
            timeout=180,
            check=False,
        )
        if proc.returncode:
            raise RuntimeError(f"{args} failed: {proc.stderr or proc.stdout[:2000]}")
        return json.loads(proc.stdout)

    graph("init", "--template", "command", "--checked", "--name", "rally.query")
    graph("add", "db.sqlite@^4.0.0", "--packages", sources)
    plan = graph(
        "call",
        ".graphc/graph.sqlite",
        "stdlib.compose",
        "--policy",
        "tested",
        data={"request": request(packages)},
    )
    if plan["status"] != "compatible":
        raise RuntimeError(plan["obligations"])
    assert [s["key"] for s in plan["steps"]] == [
        "db.sqlite.open", "db.sqlite.query_int_by", "db.sqlite.close"
    ]
    assert not any(o["code"] == "unused_external_result" for o in plan["obligations"])
    assert plan["semantic_obligations"]["max_calls"] == GRANTS
    manifest = plan["resolution"]["manifest"]
    entry = plan["entry"]
    tests = list(fixtures(packages, entry))
    write(
        work / "graphc.app.json",
        {
            "format": "graphc.app/2",
            "kind": "command",
            "entry": entry,
            "obligations": manifest["request"]["recovery"],
        },
    )
    write(work / "graph.json", {"changes": plan["changes"]})
    write(work / "tests.json", {"changes": tests})

    def checked(op, *args):
        return graph(op, "--locked", "--policy", "tested", *args)

    checked("obligations")
    checked("test")
    preview = checked("build", "--preview")
    policy = preview["semantic_obligations"]["policy"]
    assert policy == plan["semantic_obligations"]["policy"]
    summary = {
        "entry": entry,
        "policy": policy,
        "tests": len(tests),
        "live": live,
        "steps": len(plan["steps"]),
        "obligations": sorted({o["code"] for o in plan["obligations"]}),
    }
    if not live:
        return summary

    # Operator inputs for this local example. Only use a trusted checkout.
    binding = read(packages / "demo/adapters.json")["bindings"]["db.sqlite"]
    binding["grants"] = GRANTS
    approval = work / "approval.json"
    write(
        approval,
        {
            "format": "graphc.adapters/2",
            "policy": policy,
            "workspace": str(packages),
            "bindings": {"db.sqlite": binding},
            "max_resources": 1,
            "transport": None,
        },
    )
    build = checked("build", "--if-review", preview["review"], "--adapters", approval)
    database = work / "rally.sqlite"
    with sqlite3.connect(database) as db:
        db.execute("CREATE TABLE score(k INTEGER PRIMARY KEY,n INTEGER)")
        db.execute("INSERT INTO score VALUES(1,8),(2,5),(4,0)")
    db.close()
    grants = [arg for key in OPS for arg in ("--grant", key)]
    # This private fixture has no concurrent writer. The service uses a
    # single transaction when taking its live two-player snapshot.
    cases = (("1", {"ok": 8}), ("2", {"ok": 5}), ("3", {"error": 101}), ("4", {"ok": 0}))
    for key, expected in cases:
        recording = work / f"score-{key}.json"
        result = subprocess.run(
            [
                build["binary"],
                *grants,
                "--option",
                "database",
                database,
                "--record",
                recording,
                key,
            ],
            check=True,
            capture_output=True,
            text=True,
            timeout=15,
        )
        assert json.loads(result.stdout) == expected
    database.unlink()
    scores = []
    for key, expected in cases:
        replay = checked("run", "--replay", work / f"score-{key}.json", "--", key)
        assert replay["result"] == expected
        scores.append(replay["result"])
    assert not database.exists()
    summary["scores"] = scores
    # A pure group receives two completed Results. No database ticket,
    # adapter, path or grant enters the task graph.
    project = work / "margin"
    copy_margin(project)
    flags = ["--project", project, "--policy", "critical"]
    margin = graph("build", *flags)
    margins = []
    for home, away, expected in (
        (scores[0], scores[1], {"ok": 3}),
        (scores[2], scores[0], {"error": 101}),
        (scores[2], scores[2], {"error": -4}),
    ):
        arguments = [json.dumps(home), json.dumps(away)]
        outcome = graph("run", *flags, "--locked", "--", *arguments)
        assert outcome["result"] == expected and not outcome["stats"]["external_calls"]
        standalone = subprocess.check_output([margin["binary"], *arguments], timeout=15)
        assert json.loads(standalone) == expected
        margins.append(outcome["result"])
    summary["margin"] = {
        "result": margins[0],
        "one_failure": margins[1],
        "both_failed": margins[2],
        "obligations": margin["obligations"],
        "schedule": margin["tasks"]["schedule"],
        "solver_checks": margin["stats"]["solver_checks"],
    }
    for name, flags in (("warm", []), ("fresh", ["--no-cache"])):
        again = checked("build", "--adapters", approval, *flags)
        assert again["artifact"] == build["artifact"] and again["native"] == build["native"]
        assert again["semantic_obligations"] == build["semantic_obligations"]
        summary[name] = {
            key: again["stats"][key]
            for key in (
                "query_reused",
                "test_executions",
                "solver_checks",
                "compilation_executions",
                "external_calls",
                "external_replayed",
            )
        }
        for key in ("obligation_summary_executions", "obligation_summary_reused", "obligation_walks"):
            summary[name][key] = again["stats"].get(key, 0)
        assert summary[name]["external_calls"] == 0
    for key in (
        "test_executions",
        "solver_checks",
        "compilation_executions",
        "external_replayed",
        "obligation_summary_executions",
        "obligation_walks",
    ):
        assert summary["warm"][key] == 0
    assert summary["warm"]["query_reused"] > 0
    assert summary["warm"]["obligation_summary_reused"] > 0
    assert summary["fresh"]["query_reused"] == 0
    assert summary["fresh"]["compilation_executions"] > 0
    assert summary["fresh"]["external_replayed"] > 0
    assert summary["fresh"]["obligation_walks"] > 0
    assert summary["fresh"]["obligation_summary_reused"] == 0
    assert summary["fresh"]["test_executions"] >= len(tests)
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=ROOT / "build/dev")
    parser.add_argument("--packages", type=Path, default=ROOT.parent / "graphpkg/packages")
    parser.add_argument("--sources", type=Path)
    parser.add_argument(
        "--live", action="store_true", help="Trust the local Rally SQLite adapter and run it"
    )
    args = parser.parse_args()
    packages = args.packages.resolve()
    sources = (
        args.sources.resolve() if args.sources else packages / ".graphc/workspace/sources.json"
    )
    with tempfile.TemporaryDirectory() as work:
        print(
            json.dumps(run(Path(work), args.bin.resolve() / "graphc", packages, sources, args.live))
        )
