"""A declared, replayed and live native operation has three different trust scopes."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import tempfile

from native_bindings import Client, kv, program, run, save


def main(tools, root, cc):
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    baseline = kv.build(cli, cc, root)
    trust = baseline["adapter_trust"]
    assert trust["unobserved"] == sorted(kv.CAPS) and not trust["observations"]
    assert trust["basis"] == "declarations" and not trust["assumptions_discharged"]
    assert trust["providers"]["kv"]["assumptions"] == kv.MANIFEST["native"]["assumptions"]
    assert trust["lifetime_check"] == "graph"
    app, links = root / "app.sqlite", root / "links.json"
    ident = kv.identity("test.main")
    with Client(mcp, app, "--structured-only") as agent:
        call = agent.call
        guide = call("describe", topic="adapter_conformance")
        plan = call("adapter_plan", id=ident)
        assert plan["format"] == guide["format"]
        assert plan["entry"] == kv.identity("main") and plan["grants"] == sorted(kv.CAPS)
        assert plan["calls"] == dict.fromkeys(kv.CAPS, 1)
        assert not plan["live_executions"] and not plan["stats"]["test_executions"]
        assert call("adapter_plan", id=plan["entry"], error=True)["error"] == "adapter_probe"
        assert call("adapter_plan", id=ident, live=True, error=True)["error"] == "field"
        assert not call("adapter_plan", id=ident)["stats"]["query_executions"]

    probe = dict(format="graphc.adapter-probes/1", environment="memoryDB", options={},
                 grants=plan["grants"], tests=[plan["test"]])

    def build(exe, *flags, request=None, policy=None, name=links, error=None):
        output = root / exe
        cmd = [cli, "build", app, "--native", name, "--exe", output, *flags]
        if request is not None:
            cmd += ["--probe", save(root / "probe.json", request)]
        if policy is not None:
            cmd += ["--adapter-policy", save(root / "policy.json", policy)]
        answer = run(root, *cmd, error=error)
        assert output.exists() == (error is None)
        return answer

    runs = [build(name, *flags, request=probe) for name, flags in
            [("one", []), ("two", []), ("fresh", ["--no-cache"])]]
    for data in runs:
        record = data["conformance"]
        assert record["status"] == "passed" and record["live_executions"] == 1
        assert record["tests"] == probe["tests"] and record["providers"] == trust["identities"]
        assert record["resolution"] == trust["resolution"] and data["artifact"] == baseline["artifact"]
        assert record["executable"] == data["executable"]
        text = json.dumps(record)
        assert "nonce" not in text and str(root) not in text and "args" not in text
    assert not runs[1]["stats"]["test_executions"] and runs[2]["stats"]["test_executions"] > 0
    policy = dict(format="graphc.adapter-policy/1", environment="memoryDB",
                  observations=[runs[0]["conformance"]], require=sorted(kv.CAPS))
    for label, flags in [("warm", []), ("cold", ["--no-cache"])]:
        result = build(label, *flags, policy=policy)["adapter_trust"]
        assert not result["unobserved"] and result["observed_calls"] == plan["calls"]
        assert result["basis"] == "operator_supplied_samples" and result["live_executions"] == 0
        assert not result["assumptions_discharged"]
        if label == "warm":
            earlier = result
        else:
            assert earlier == result
    build("wrongTarget", "-O2", policy=policy, error="adapter_policy")
    build("wrongEnv", policy=dict(policy, environment="other"), error="adapter_policy")
    build("missing", policy=dict(policy, require=["sqlite.extra"]), error="adapter_policy")
    edited = deepcopy(policy)
    edited["observations"][0]["tests"][0]["key"] = "0"*64
    build("wrongDigest", policy=edited, error="adapter_policy")
    build("wrongTest", request=dict(probe, tests=edited["observations"][0]["tests"]),
          error="adapter_probe")
    build("missingGrant", request=dict(probe, grants=plan["grants"][1:]), error="adapter_probe")
    build("duplicate", request=dict(probe, tests=probe["tests"]*2), error="adapter_probe")
    program(root/"one", *kv.GRANTS, "--record", root/"log", "--probe-stream", "42",
            error="capability_denied")
    assert not (root/"log").exists()

    # An ABI-compatible adapter may return different values. Reject both
    # the stale observation and an actual bad run before exposing a binary.
    src = (kv.HERE / "adapter.c").read_text()
    for label, replacement, expected in [
        ("other", "0", "adapter_probe"), ("crash", "(abort(), 0)", "worker_signal")]:
        changed = json.loads(links.read_text())
        path = root / (label+".c")
        path.write_text("#include <stdlib.h>\n" + src.replace("sqlite3_column_int64(stmt, 0)",replacement))
        changed["bindings"]["kv"].update(kv.adapter(cc, path, root/(label+".o")))
        new = save(root/(label+".json"), changed)
        build(label+"Stale", name=new, policy=policy, error="adapter_policy")
        failed = build(label+"Live", name=new, request=probe, error=expected)
        if expected == "adapter_probe":
            assert failed["node"] == ident and "sqlite.get" in failed["message"]
    with Client(mcp, app, "--allow-spec-changes") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        payload = call("query", id=ident, fields=["payload"])["payload"]
        call("mutate", tx=tx, id=ident, payload=dict(payload, suite="integration"))
        assert call("commit", tx=tx)["ok"]
        assert call("adapter_plan", id=ident)["test"] != plan["test"]
    build("changedTest", policy=policy, error="adapter_policy")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(args.bin.resolve(), Path(work) / "db", args.cc)
