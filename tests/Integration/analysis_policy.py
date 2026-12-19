"""Enforce reviewed verification questions on real commits, builds and reloads."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import tempfile

from service import Client
from completion import EVENT, OLD, pins, publish, review_policy, tracker


def command(cli, root, *args, status=0):
    p = subprocess.run([cli, *args], cwd=root, input="", text=True, capture_output=True, timeout=60)
    assert p.returncode == status, (p.returncode, p.stdout[:1200], p.stderr[:800])
    return json.loads(p.stderr if status == 1 else p.stdout)


def main(tools, root):
    db, mcp, cli = root / "policies.sqlite", tools / "graph-mcp", tools / "graphc"
    grant = "--allow-spec-changes"

    def file(data, name="policy"):
        dst = root / (name + ".json")
        dst.write_text(json.dumps(data))
        return ["--policy-file", dst]

    def minimal(*rules):
        return {"format": "graphc.policy/2", "require": [], "analyses": rules}

    with Client(mcp, db, grant) as agent:
        call = agent.call
        changes = tracker(call("describe", topic="crash_consistency")["action"])
        # The reference pin must follow calls all the way to this helper.
        reference = changes[1]["args"]["payload"]
        changes.append(deepcopy(changes[1]))
        changes[-1]["args"].update(id="$helper", name="helper")
        reference["body"] = ["call", "$helper", EVENT, OLD]
        ids = publish(call, changes)
        policy, artifacts = review_policy(call, ids)

    rules = policy["analyses"]
    cert, trans = rules[1], rules[2]
    untrusted = dict(rules[-1])
    del untrusted["references"]
    for entry in [[], [cert, cert], [dict(cert, request={"mode": "pin"})],
                  [dict(trans, request={"candidate": ids["merge"]})], [untrusted],
                  [dict(cert, ignore_failure=True)], [dict(cert, op="graph.check_certificate")],
                  [dict(cert, references={})], [dict(rules[-1], references={"observe": "0"*64})],
                  [dict(trans, op="graph.verify_temporal", request={"initial": 0, "trace_offset": 1})]]:
        error = command(cli, root, "verify", db, *file(minimal(*entry)), status=1)
        assert error["error"] == "policy", error
    command(cli, root, "verify", db, *file({**policy, "format": "graphc.policy/1"}), status=1)
    gate = file(policy)
    with Client(mcp, db, *gate, grant) as agent:
        call = agent.call
        info = call("describe", topic="policy")
        assert info["analyses"] == 7 and info["format"] == "graphc.policy/2"
        policy_digest = info["policy_digest"]
        page = call("requirements", id=ids["merge"], limit=1)
        assert page["format"] == info["format"] and page["total"] == 2 and page["next"] == 1
        assert page["items"][0]["op"] == "graph.verify_distributed"
        assert call("requirements")["total"] == 8
        assert call("verify", policy="default", error=True)["error"] == "policy"
        assert "analysis_checks" not in call("verify", id=ids["merge"])
        report = call("verify", verbose=True)
        results = [r for r in report["results"] if r["kind"] == "analysis"]
        assert report["analysis_checks"] == len(results) == 7
        assert {r["status"] for r in results} == {"proven", "determinate"}
        assert set(artifacts.values()) <= {r["evidence"] for r in results}
        assert report["obligations"] == 8
        unused = call("find", mode="unused", roots=[ids["step"]])
        assert unused["total"] == 0, unused
        assert call("verify")["stats"]["query_executions"] == 0
        # A harmless refactor of the reference still needs the operator to
        # authorize the new model. Changing only the tested side is different.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["helper"], body=["bit_or", EVENT, OLD])
        failure = call("commit", tx=tx, error=True)
        assert len(failure["diagnostics"]) == 3, failure
        assert all(d["error"] == "reference_mismatch" and d["role"] == "specification"
                   for d in failure["diagnostics"])
        call("abort", tx=tx)
        # Reject a changed observer even when it would be equivalent.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["observe"], body=["let", ["at", EVENT, 0], ["local", 0]])
        failure = call("verify", tx=tx, error=True)
        assert failure["diagnostics"][0]["role"] == "observe"
        call("abort", tx=tx)
        live = call("live_start", id=ids["step"], state=0)
        live = call("live_step", **pins(live), event=1)

        # The graph is still well typed and all attached contracts still pass.
        # Only the reviewed transition and progress requirements prohibit this edit.
        broken = ["record", {"state": OLD, "action": False}]
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["step"], body=broken)
        assert call("verify", tx=tx, id=ids["step"])["ok"]
        failure = call("commit", tx=tx, error=True)
        denied = failure["diagnostics"][0]
        assert denied["error"] == "analysis_failed" and denied["status"] == "disproven", failure
        assert denied["op"] == "graph.verify_temporal" and denied["evidence"]
        call("abort", tx=tx)

        original = call("query", id=ids["step"], fields=["payload"])["payload"]["body"]
        other = {"op": "graph.mutate", "args": {"id": ids["step"], "body": broken}}
        with Client(mcp, db) as author:
            publish(author.call, [other])
        # A session with a different policy advanced the head. It cannot
        # cause an already active process to accept the broken transition.
        rejected = call("reload", **pins(live), preview=True, error=True)
        assert rejected["status"] == "rejected" and rejected["active"]["state"] == 1
        live = call("live_step", **pins(live), event=2)
        assert live["state"] == 3
        binary = root / "should-not-exist"
        failed = command(cli, root, "build", db, "--root", ids["step"], "--exe", binary,
                         *gate, status=2)
        assert failed["diagnostics"][0]["op"] == "graph.verify_temporal" and not binary.exists()
        publish(call, [{"op": "graph.mutate", "args": {"id": ids["step"], "body": original}}])
        assert call("reload", **pins(live), preview=True)["analysis_checks"] == 7
        call("live_stop", **pins(live))

    reverse = file({**policy, "analyses": list(reversed(rules))}, "reverse")
    warm = command(cli, root, "verify", db, *reverse, "--verbose")
    fresh = command(cli, root, "verify", db, *gate, "--verbose", "--no-cache")
    assert warm["policy_digest"] == fresh["policy_digest"] == policy_digest
    assert warm["stats"]["query_executions"] == 0 and not fresh["stats"]["query_reused"]
    assert warm["results"] == fresh["results"]
    executable = root / "tracker"
    built = command(cli, root, "build", db, *gate, "--root", ids["step"], "--exe", executable)
    assert built["policy_digest"] == policy_digest
    assert command(executable, root, "2", "1") == {"action": True, "state": 3}
    wasm = root / "browser"
    denied = command(cli, root, "build", db, *gate, "--root", ids["step"], "--wasm", wasm, status=1)
    assert denied["error"] == "policy" and not wasm.exists()
    capped = deepcopy(rules[3])
    capped["request"]["max_states"] = 1
    failure = command(cli, root, "verify", db, *file(minimal(capped)), status=2)
    assert failure["diagnostics"][0]["status"] == "unknown"
    weak = dict(rules[0], request={"intent": False})
    failure = command(cli, root, "verify", db, *file(minimal(weak)), status=2)
    assert failure["diagnostics"][0]["status"] == "violates_intent"
    wrong = dict(cert, id=ids["merge"])
    failure = command(cli, root, "verify", db, *file(minimal(wrong)), status=2)
    assert failure["diagnostics"][0]["error"] == "missing_subject"
    narrowed = dict(trans, request={"requires": False})
    failure = command(cli, root, "verify", db, *file(minimal(narrowed)), status=2)
    assert failure["diagnostics"][0]["status"] == "unsupported"

    # Checked source applications and locked builds use the same policy.
    app = root / "app"
    app.mkdir()
    with Client(mcp, None, "--project", app, grant) as agent:
        agent.call("app_init", template="command", checked=True)
        entry = agent.call("app_obligations")["entry"]
    app_gate = file(minimal({"op": "graph.validate_translation", "id": entry}), "app_policy")
    with Client(mcp, None, "--project", app, grant, *app_gate) as agent:
        assert agent.call("app_obligations")["analysis_checks"] == 1
        assert agent.call("app_test")["analysis_checks"] == 1
        assert agent.call("app_preview", wasm=True, error=True)["error"] == "policy"
        assert agent.call("app_preview", webgpu=True, error=True)["error"] == "policy"
        reviewed = agent.call("app_preview")
        assert agent.call("app_build", if_review=reviewed["review"])["analysis_checks"] == 1
    with Client(mcp, None, "--project", app, grant, *app_gate) as agent:
        assert agent.call("app_build", locked=True)["analysis_checks"] == 1
    assert command(cli, app, "build", "--locked", *app_gate)["analysis_checks"] == 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
