"""Use signed test observations in fresh stores without importing code or proofs."""
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

cli, example = sys.argv[1:]
graph = json.loads(Path(example).read_text())
increment, _, unit, integration, claim, _ = [c["args"]["id"] for c in graph["changes"]]
prop = "20000000-0000-4000-8000-000000000008"
graph["changes"].append({"op": "graph.add_test", "args": {
    "id": prop, "subject": increment, "suite": "property", "seed": 11, "cases": 5,
    "predicate": ["eq", ["result"], ["add", ["arg", 0], 1]]}})
tests = {unit, integration, prop}
policy = ["--policy", "release", "--jobs", "2"]


def run(*args, data=None, status=0):
    cmd = subprocess.run([cli, *args], input=json.dumps(data) if data else "", text=True,
                         capture_output=True, timeout=60)
    assert cmd.returncode == status, cmd
    return json.loads(cmd.stdout)


def check(label, report, hits, started):
    if "staging_stats" in report:
        staging = report["staging_stats"]
        assert staging["test_executions"] == staging["test_reused"] == 0, report
    stats = report["stats"]
    executed = len(tests) - hits
    assert stats["test_reused"] == hits, report
    assert stats["test_executions"] == stats["test_activations"] == executed, report
    actual = stats["jit_links"] + stats["test_template_hits"]
    assert executed <= actual <= executed + stats["test_template_startup_failures"], report
    assert stats["solver_checks"] > 0, report
    print(json.dumps({"case": label, "eligible": len(tests), "hits": hits, "misses": executed,
                      "test_executions": stats["test_executions"], "solver_checks": stats["solver_checks"],
                      "elapsed_ms": round((time.monotonic() - started) * 1000, 2)}))


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    source, key, cas = root / "source.sqlite", root / "worker.gckey", root / "tests"
    started = time.monotonic()
    cold = run("apply", source, *policy, data=graph)
    check("cold", cold, 0, started)
    expected = run("verify", source, *policy, "--verbose")["results"]
    worker = run("cache", "keygen", key)["worker"]
    batch = run("cache", "export", source, cas, "--sign", key, *policy, "--tests-only")
    assert batch["records"] == len(tests) and batch["worker"] == worker and batch["tests_only"]

    def consume(label, reused, data=graph, options=(), failure=None):
        db = root / (label + ".sqlite")
        receipt = run("cache", "import", db, cas, batch["manifest"], "--trust", worker, "--tests-only")
        assert receipt["inserted"] == len(tests) and receipt["tests_only"]
        start = time.monotonic()
        report = run("apply", db, *policy, *options, data=data, status=2 if failure else 0)
        check(label, report, len(reused), start)
        if failure:
            assert not report["ok"] and "committed" not in report
            assert failure in {(r["obligation"], r["status"]) for r in report["results"]}, report
            return
        assert report["ok"] and report["reproducible_artifacts"] == 2
        for node in tests:
            info = run("call", db, "graph.explain", *options, data={"id": node})
            assert info["query"] == "run_test" and info["cache_status"] == "current", info
            if node in reused:
                assert info["origin"] == "worker" and info["worker"] == worker, info
            else:
                assert info["origin"] == "local", info
        return db

    warm = consume("warm", tests)
    verified = run("verify", warm, *policy, "--verbose")
    assert verified["snapshot"] == cold["snapshot"] and verified["results"] == expected
    started = time.monotonic()
    fresh = run("verify", warm, *policy, "--verbose", "--no-cache")
    check("disabled", fresh, 0, started)
    assert fresh["snapshot"] == cold["snapshot"] and fresh["results"] == expected
    assert fresh["stats"]["query_reused"] == 0

    changed = deepcopy(graph)
    changed["changes"][2]["args"].update(args=[3], expected=4)
    consume("input", tests - {unit}, changed)
    changed = deepcopy(graph)
    changed["changes"][-1]["args"]["predicate"][0] = "ne"
    consume("predicate", tests - {prop}, changed, failure=(prop, "failed"))
    changed = deepcopy(graph)
    changed["changes"][1]["args"]["payload"]["body"] = ["add", ["call", increment, ["arg", 0]], 1]
    consume("caller", tests - {integration}, changed)
    changed = deepcopy(graph)
    changed["changes"][0]["args"]["payload"]["body"] = ["sub", ["arg", 0], -1]
    consume("transitive-callee", set(), changed)
    changed = deepcopy(graph)
    changed["changes"][0]["args"]["payload"]["interface"]["params"].append("i64")
    changed["changes"][1]["args"]["payload"]["body"] = [
        "call", increment, ["call", increment, ["arg", 0], 0], 0]
    changed["changes"][2]["args"]["args"].append(0)
    signature = consume("signature", set(), changed)
    consume("optimization", set(), options=["-O2"])
    host = consume("host-cpu", set(), options=["-Ohost"])
    consume("runtime-limit", set(), options=["--timeout-ms", "12000"])

    # Changes in the selected signature and CPU profile must agree with fresh
    # processing, while a different coverage rule may reuse the same test data.
    for db, options in [(signature, ()), (host, ("-Ohost",))]:
        current = run("verify", db, *policy, *options, "--verbose")
        assert current["stats"]["test_reused"] == len(tests), current
        assert current["stats"]["test_executions"] == 0, current
        fresh = run("verify", db, *policy, *options, "--verbose", "--no-cache")
        assert fresh["results"] == current["results"], (current, fresh)
        assert fresh["stats"]["test_executions"] == len(tests), fresh
    tested = ("--policy", "tested", "--verbose")
    changed_policy = run("verify", warm, *tested, status=2)
    fresh_policy = run("verify", warm, *tested, "--no-cache", status=2)
    assert changed_policy["stats"]["test_reused"] == len(tests), changed_policy
    for field in ("diagnostics", "results"):
        assert changed_policy[field] == fresh_policy[field]
    assert any(row["error"] == "missing_test" for row in changed_policy["diagnostics"])

    # Passing empirical observations must not discharge failed or unresolved proofs.
    changed = deepcopy(graph)
    changed["changes"][4]["args"]["payload"]["contract"]["ensures"] = False
    consume("false-contract", tests, changed, failure=(claim, "disproven"))
    consume("inconclusive", tests, options=["--solver-rlimit", "1"], failure=(claim, "unknown"))
