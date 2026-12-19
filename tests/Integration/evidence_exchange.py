"""Signed, dependency-tracked transfer of parameterized policy analyses."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import sqlite3
import tempfile

from analysis_policy import command
from completion import publish, review_policy, tracker
from service import Client
from tensor import binary


def fixture(mcp, db, webgpu):
    with Client(mcp, db, "--allow-spec-changes") as session:
        call = session.call
        changes = tracker(call("describe", topic="crash_consistency")["action"])
        changes.append(binary("plus", "add"))
        ids = publish(call, changes)
        policy, _ = review_policy(call, ids)
    for part in ["backend", "metal_checked"] + (["webgpu"] if webgpu else []):
        policy["analyses"].append({"op": "graph.validate_translation", "id": ids["plus"],
                                   "request": {"stage": part}})
    return ids, policy


def main(tools, root, browser):
    cli = tools / "graphc"
    src, dst = root / "source.sqlite", root / "dest.sqlite"
    key, cas, graph = root / "worker.gckey", root / "batches", root / "graph.gca"
    gate = root / "policy.json"
    options = ["--policy-file", gate, "--verbose"]
    def run(*args, **kwargs):
        return command(cli, root, *args, **kwargs)

    ids, policy = fixture(tools / "graph-mcp", src, browser)
    gate.write_text(json.dumps(policy))
    pin = run("cache", "keygen", key)["worker"]
    send = ["cache", "export", src, cas, "--sign", key, *options]
    pending = run(*send, status=2)
    assert not pending["ok"] and not cas.exists()
    assert pending["stats"]["query_executions"] == 0
    cold = run("verify", src, *options)
    assert cold["analysis_checks"] == len(policy["analyses"])
    assert cold["stats"]["solver_checks"] and cold["stats"]["compilation_executions"]
    archive = run("snapshot", "export", src, graph)
    batch = run(*send)
    assert batch["version"] == 2 and batch["snapshot"] == archive["snapshot"]
    assert batch["stats"]["query_executions"] == 0 and batch["stats"]["solver_checks"] == 0
    assert run(*send)["manifest"] == batch["manifest"]
    transfer = ["cache", "import", dst, cas, batch["manifest"], "--trust", pin, "--expect-snapshot"]
    assert run(*transfer, "0"*64, status=1)["error"] == "snapshot_mismatch"
    with sqlite3.connect(dst) as db:
        assert db.execute("SELECT COUNT(*) FROM query_results").fetchone()[0] == 0
    receipt = run(*transfer, archive["snapshot"])
    assert receipt["version"] == 2 and receipt["inserted"] == batch["records"]
    assert run(*transfer, archive["snapshot"])["inserted"] == 0
    imported = run("snapshot", "import", dst, graph, "--expect", archive["archive"],
                   "--allow-spec-changes", *options)
    assert imported["results"] == cold["results"]
    for report in [imported, run("verify", dst, *options)]:
        stats = report["stats"]
        assert stats["solver_checks"] == stats["query_executions"] == stats["compilation_executions"] == 0
        assert stats["query_reused"] > 0 and not stats.get("validation_links")
    audited = run("verify", dst, *options, "--no-cache")
    assert audited["results"] == cold["results"] and audited["stats"]["query_reused"] == 0
    assert audited["stats"]["solver_checks"] > 0
    assert run("cache", "export", dst, cas, "--sign", key, *options, status=1)["error"] == "cache_origin"
    # Change one proof question. Previously selected finite steps can be
    # reused under their original keys, never the outer result.
    changed = deepcopy(policy)
    rule = next(row for row in changed["analyses"] if row["op"] == "graph.verify_temporal")
    rule["request"]["events"] = [2, 1]
    gate.write_text(json.dumps(changed))
    other = run("verify", dst, *options)
    assert other["ok"] and other["stats"]["query_executions"] > 0
    assert other["results"] == run("verify", dst, *options, "--no-cache")["results"]
    gate.write_text(json.dumps(policy))
    assert run("verify", dst, *options)["stats"]["query_executions"] == 0
    with Client(tools / "graph-mcp", dst, "--policy-file", gate) as session:
        call = session.call
        artifact = call("validate_translation", id=ids["plus"], request={"stage": "metal_checked"})
        assert artifact["stats"]["query_executions"] == 0
        assert call("execute", id=ids["plus"], args=[7, 9])["result"] == 16


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--browser", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.browser)
