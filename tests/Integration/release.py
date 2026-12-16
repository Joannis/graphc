"""Policy resolution, deterministic native export and a second independent consumer."""
from pathlib import Path
import json
import subprocess
import sys
import tempfile

cli, graph, compiler = sys.argv[1:]
example = Path(graph).read_text()
first, second, unit, integration, *_ = [change["args"]["id"]
                                        for change in json.loads(example)["changes"]]


def run(*words, payload="", status=0):
    cmd = subprocess.run([cli, *words], input=payload, text=True,
                         capture_output=True, timeout=30)
    assert cmd.returncode == status, cmd
    return json.loads(cmd.stderr if status == 1 else cmd.stdout)


def files(directory):
    return {entry.name: entry.read_bytes() for entry in directory.iterdir()}


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    producer, consumer = root / "source.sqlite", root / "peer.sqlite"
    policy = ["--policy", "release", "--jobs", "4"]
    # An unclassified test cannot discharge the integration requirement.
    missing = json.loads(example)
    del missing["changes"][3]["args"]["suite"]
    blocked = run("apply", producer, *policy, payload=json.dumps(missing), status=2)
    assert not blocked["ok"] and "committed" not in blocked
    assert blocked["diagnostics"][0]["error"] == "missing_integration"
    assert run("call", producer, "graph.search")["total"] == 0
    run("apply", producer, *policy, payload=example)
    verified = run("verify", producer, *policy, "--verbose")
    assert verified["reproducible_artifacts"] == 2 and verified["obligations"] == 6
    assert verified["stats"]["query_executions"] == 0
    checks = {e["subject"]: e["object"] for e in verified["results"]
              if e["kind"] == "reproducible_artifact" and e["status"] == "passed"}
    assert set(checks) == {first, second}
    kind = run("call", producer, "graph.query",
               payload=json.dumps({"id": integration, "fields": ["suite"]}))
    assert kind["suite"] == "integration"
    original = run("build", producer, *policy, "--out", root / "a")
    assert original["units"] == 2 and original["verified_policy"] == "release"
    assert original["stats"]["query_executions"] == 0
    assert verified["commit"] == original["commit"]
    run("call", producer, "graph.branch", payload=json.dumps({"name": "candidate"}))
    baseline = files(root / "a")
    assert set(baseline) == {"manifest.jsonl", "graphc.h", "graphc_guards.c",
                             first + ".o", second + ".o"}
    header, *rows = map(json.loads, baseline["manifest.jsonl"].splitlines())
    assert header["digest"] == original["artifact"] and header["units"] == 2
    assert [entry["id"] for entry in rows] == [first, second]
    for entry in rows:
        obj = baseline[entry["file"]]
        assert len(obj) == entry["size"] and entry["object"] == checks[entry["id"]]
        assert entry["symbol"].encode() in obj and entry["entry"].encode() in obj
    # Have the system linker resolve the exported API and the call from
    # twice to increment. No generated instructions run in this process.
    entry = rows[1]["entry"]
    assert entry == "entry_graphc_fn_" + second.replace("-", "")
    objects = [root / "a" / unit["file"] for unit in rows]
    subprocess.run([compiler, "-std=c11", f"-DGRAPH_ENTRY={entry}",
                    Path(__file__).with_name("link.c"), *objects, "-o", root / "linked"],
                   check=True, timeout=30)
    assert (root / "linked").stat().st_size > 0
    assert run("build", producer, "--out", root / "a", status=1)["error"] == "file"
    assert files(root / "a") == baseline
    assert run("build", producer, "--root", first)["units"] == 1
    assert run("build", producer, "--root", second)["artifact"] == original["artifact"]
    assert run("build", producer, "--root", unit, status=1)["error"] == "type"
    independent = run("build", producer, *policy, "--out", root / "b", "--no-cache")
    assert independent["stats"]["query_reused"] == 0
    assert independent["stats"]["reproduction_compilations"] == 2
    assert files(root / "b") == baseline
    assert run("build", producer, "-O2")["artifact"] != original["artifact"]

    # Test-only and metadata changes leave the object set unchanged.
    edit = {"changes": [
        {"op": "graph.mutate", "args": {"id": unit, "payload": {
            "subject": first, "args": [1], "expected": 2}}},
        {"op": "graph.mutate", "args": {"id": first, "name": "renamed"}},
    ]}
    assert run("apply", producer, *policy, payload=json.dumps(edit), status=1)["error"] == "protected"
    changed = run("apply", producer, "--allow-spec-changes", *policy, payload=json.dumps(edit))
    assert changed["stats"]["test_executions"] == 1
    assert changed["stats"]["compilation_executions"] == 0
    assert changed["snapshot"] != verified["snapshot"]
    new = run("build", producer, *policy, "--out", root / "c")
    assert new["artifact"] == original["artifact"] and files(root / "c") == baseline

    # Import and verify the current snapshot including reproducibility observations.
    key, cas = root / "producer.gckey", root / "cas"
    pin = run("cache", "keygen", key)["worker"]
    # A missing optimized test result must not produce an attestation or
    # run the worker while attempting to satisfy a release gate.
    denied = run("cache", "export", producer, cas, "--sign", key, *policy, "-O2", status=2)
    assert not denied["ok"] and denied["stats"]["query_executions"] == 0
    assert any(d["error"] == "cache_miss" for d in denied["diagnostics"])
    assert not cas.exists()
    rejected = run("cache", "export", producer, cas, "--sign", key,
                   "--policy", "tested", status=2)
    assert any(d["error"] == "missing_test" for d in rejected["diagnostics"])
    assert not cas.exists()
    selected = []
    for selector in (["--branch", "candidate"], ["--snapshot", str(original["commit"])]):
        check = run("verify", producer, *policy, *selector)
        artifact = run("build", producer, *policy, *selector)
        prior = run("cache", "export", producer, cas, "--sign", key, *policy, *selector)
        for reply in (check, artifact, prior):
            assert reply["snapshot"] == original["snapshot"] and reply["commit"] == original["commit"]
            assert reply["stats"]["query_executions"] == 0
        assert prior["verified_policy"] == "release" and prior["records"] == 14
        selected.append(prior["manifest"])
    assert selected[0] == selected[1]
    for command in [("verify", producer), ("build", producer),
                    ("cache", "export", producer, cas, "--sign", key)]:
        for invalid in [("--branch", "main", "--snapshot", "2"), ("--snapshot", "0"),
                        ("--policy", "release", "--policy", "default")]:
            assert run(*command, *invalid, status=1)["error"] == "usage"
    signed = run("cache", "export", producer, cas, "--sign", key)
    assert signed["records"] == 14
    assert signed["manifest"] != selected[0] and signed["snapshot"] == changed["snapshot"]
    run("cache", "import", consumer, cas, signed["manifest"], "--trust", pin)
    replica = json.loads(example)
    replica["changes"][0]["args"]["name"] = "renamed"
    replica["changes"][2]["args"].update(args=[1], expected=2)
    warm = run("apply", consumer, *policy, payload=json.dumps(replica))
    assert warm["ok"] and warm["stats"]["query_executions"] == 0
    observation = run("call", consumer, "graph.explain",
                      payload=json.dumps({"id": second, "query": "reproduce", "verbose": True}))
    assert observation["cache_status"] == "current" and observation["origin"] == "worker"
    assert observation["worker"] == pin and "duration_ns" not in observation
    assert observation["stats"]["query_executions"] == 0
    assert warm["reproducible_artifacts"] == 2
    assert run("build", consumer, *policy, "--out", root / "d")["artifact"] == new["artifact"]
    assert files(root / "d") == baseline
    # Gate checked before emitting files.
    remove = {"changes": [{"op": "graph.remove", "args": {"id": integration}}]}
    run("apply", consumer, "--allow-spec-changes", payload=json.dumps(remove))
    assert not run("build", consumer, *policy, "--out", root / "blocked", status=2)["ok"]
    assert not (root / "blocked").exists()
