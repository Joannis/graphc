"""Exercise trusted evidence policies through actual CLI and MCP publication paths."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, server, examples = map(Path, sys.argv[1:])
sys.path.insert(0, str(examples))
from agent import Client


def command(*args, payload=None, status=0):
    run = subprocess.run(
        [cli, *args],
        check=False,
        input=json.dumps(payload) if payload else "",
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert run.returncode == status, (args, run)
    assert not (run.stdout if status == 1 else run.stderr)
    return json.loads(run.stderr if status == 1 else run.stdout)


def file(root, name, policy):
    path = root / name
    path.write_text(json.dumps(policy))
    return ["--policy-file", path]


def denied(result, code, id=None):
    assert not result["ok"] and "committed" not in result, result
    assert result["policy"] == "custom" and len(result["policy_digest"]) == 64
    diagnostic = next(d for d in result["diagnostics"] if d["error"] == code)
    if id:
        assert diagnostic["node"] == id
    assert result["stats"]["test_executions"] == result["stats"]["compilation_executions"] == 0
    return diagnostic


baseline = json.loads((examples / "release.json").read_text())
module = json.loads((examples / "release-api.json").read_text())
policy = json.loads((examples / "release-policy.json").read_text())
inc, twice, unit, integration, claim, parent = [c["args"]["id"] for c in baseline["changes"]]
exports = module["changes"][0]["args"]["id"]
spec = "--allow-spec-changes"


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "policy.sqlite"
    required = file(root, "requirements with spaces.json", policy)
    mismatch = file(root, "wrong.json", {**policy, "pins": {unit: "0" * 64}})
    redirected = file(root, "interface.json", {**policy, "public_interface": "0" * 64})
    missing = root / "missing.json"
    invalid = root / "invalid.json"
    for text, code in [
        ('{"format":"graphc.policy/1","require":[],"require":[]}', "json"),
        (" " * (1024 * 1024 + 1), "policy"),
        (json.dumps({**policy, "ignore_failures": True}), "policy"),
    ]:
        invalid.write_text(text)
        error = command("apply", db, "--policy-file", invalid, payload=baseline, status=1)
        assert error["error"] == code
    for flags in [
        ["--policy-file", missing],
        ["--policy-file", root],
        ["--policy-file", "--no-cache"],
        required + required,
        required + ["--policy", "default"],
        ["--policy", "critical"] + required,
    ]:
        command("apply", db, *flags, payload=baseline, status=1)
        assert not db.exists()
    assert "--policy-file FILE" in command("verify", "--help")["options"]
    # A missing public surface stops publication even when all other checks can pass.
    denied(command("apply", db, *required, payload=baseline, status=2), "interface_mismatch")
    assert command("call", db, "graph.search")["total"] == 0
    complete = {"changes": baseline["changes"] + module["changes"]}
    first = command("apply", db, spec, *required, payload=complete)
    identity = first["policy_digest"]
    assert identity == "fed47a52e19e50aeb27bc8df3e0786f67178e5a052ad343008466f7c66302e97"
    assert first["reproducible_artifacts"] == 2 and first["obligations"] == 6
    for other in (required, ["--policy", "release"], ["--policy", "critical"]):
        warm = command("verify", db, *other)
        assert warm["ok"] and warm["stats"]["query_executions"] == 0
    reply = command("run", db, *required, "--", "40")
    assert reply["result"] == 42 and reply["verified_policy"] == "custom"
    assert reply["policy_digest"] == identity
    independent = command("run", db, *required, "--no-cache", "--", "40")
    assert independent["result"] == 42 and independent["stats"]["query_reused"] == 0
    app = root / "twice"
    built = command("build", db, *required, "--exe", app)
    assert built["policy_digest"] == identity and native(app, "40") == "42"

    # A failed check may neither publish an executable nor sign an existing cache.
    wrong = root / "denied"
    key = root / "worker"
    command("cache", "keygen", key)
    for args in [
        ["verify", db],
        ["build", db, "--out", wrong],
        ["build", db, "--exe", wrong],
        ["run", db],
        ["cache", "export", db, wrong, "--sign", key],
    ]:
        result = command(*args, *mismatch, status=2)
        diag = denied(result, "pin_mismatch", unit)
        assert diag["actual"] == policy["pins"][unit] and diag["expected"] == "0" * 64
        assert not wrong.exists()
    denied(command("verify", db, *redirected, status=2), "interface_mismatch")
    approved = command("cache", "export", db, root / "cache", "--sign", key, *required)
    assert approved["policy_digest"] == identity and approved["stats"]["query_executions"] == 0
    archive = root / "source.gcs"
    command("snapshot", "export", db, archive)
    fresh = root / "fresh.sqlite"
    denied(
        command("snapshot", "import", fresh, archive, spec, *mismatch, status=2),
        "pin_mismatch",
        unit,
    )
    assert command("call", fresh, "graph.search")["total"] == 0
    result = command("snapshot", "import", fresh, archive, spec, *required)
    assert result["policy_digest"] == identity and result["snapshot"] == first["snapshot"]

    with Client(server, db, *required, spec, "--structured-only") as agent:
        call = agent.call
        # The trusted operator's launch decision stays fixed for the session.
        required[1].write_text('{"format":"graphc.policy/1","require":[]}')
        intro = call("describe", topic="policy")
        assert intro["policy_digest"] == identity and intro["publication"] == "custom"
        assert intro["pins"] == 4 and intro["subjects"] == 2
        page = call("requirements", limit=2)
        assert page["policy_digest"] == identity and page["total"] == 6
        assert page["public_interface"] == policy["public_interface"]
        assert [x["id"] for x in page["items"]] == [inc, twice]
        rest = call("requirements", offset=page["next"])
        assert {x["id"]: x["revision"] for x in rest["items"]} == policy["pins"]
        assert call("requirements", id=unit)["items"] == rest["items"][:1]
        assert call("requirements", id=exports)["total"] == 0
        assert call("verify", policy="default", error=True)["error"] == "policy"
        assert "policy_digest" not in call("verify", id=inc)
        assert call("verify", module=exports)["policy_digest"] == identity

        opened = call("begin")
        assert opened["policy_digest"] == identity
        tx = opened["tx"]
        call("remove", tx=tx, id=unit)
        denied(call("commit", tx=tx, error=True), "pin_mismatch", unit)
        # Replacing a pinned test with a different passing example cannot satisfy the pin.
        call("add_test", tx=tx, subject=inc, id=unit, args=[1], expected=2)
        denied(call("verify", tx=tx, error=True), "pin_mismatch", unit)
        denied(call("commit", tx=tx, error=True), "pin_mismatch", unit)
        call("abort", tx=tx)
        assert call("history")["head"] == first["committed"]

        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=inc, body=["sub", ["arg", 0], -1])
        changed = call("verify", tx=tx, verbose=True)
        for query, nodes in (
            ("compile", [inc]),
            ("reproduce", [inc]),
            ("verify_contract", [claim]),
            ("run_test", [unit, integration]),
        ):
            assert sorted(changed["stats"]["queries"][query]["nodes"]) == nodes, changed
        published = call("commit", tx=tx)
        assert (
            published["policy_digest"] == identity and published["stats"]["query_executions"] == 0
        )

    # An operator may separately pin just the contract, without an export module.
    simple = root / "simple.sqlite"
    rules = file(
        root,
        "rule.json",
        {"format": "graphc.policy/1", "require": [], "pins": {claim: policy["pins"][claim]}},
    )
    command("apply", simple, *rules, payload=baseline)
    weakened = {
        "changes": [
            {
                "op": "graph.mutate",
                "args": {
                    "id": claim,
                    "payload": {
                        "subject": inc,
                        "contract": {"requires": True, "ensures": True, "assumptions": []},
                    },
                },
            }
        ]
    }
    denied(
        command("apply", simple, *rules, spec, payload=weakened, status=2), "pin_mismatch", claim
    )
    assert command("verify", simple, *rules)["stats"]["query_executions"] == 0
