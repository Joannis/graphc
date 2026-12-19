"""Cross-function proofs, arbitrary adapter replies, replay and application enforcement."""
import argparse
import json
from pathlib import Path
import tempfile

from flow import create, a
from service import Client
from completion import publish

STORE = "store.commit"
LOG = "log.entry"
RESULT = ["result"]
CAPS = {STORE: {"params": ["i64"], "result": "bool"},
        LOG: {"params": ["i64"], "result": "i64"}}


def run(tools, root):
    db, mcp = root / "behavior.sqlite", tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    body = ["if", ["external", STORE, a], ["let", ["external", LOG, a], 303], 503]
    counter = ["call_count", STORE]
    success = ["eq", RESULT, 303]
    proof = ["and", ["eq", counter, 1],
             ["and", ["eq", ["call_arg", STORE, 0, 0], ["add", a, 1]],
              ["and", ["eq", success, ["call_result", STORE, 0]],
               ["if", success, ["lt", ["call_order", STORE, 0], ["call_order", LOG, 0]],
                ["eq", ["call_count", LOG], 0]]]]]
    question = {"ensures": proof}
    with Client(mcp, db, *flags) as agent:
        call = agent.call
        guide = call("describe", topic="behavior")
        ids = publish(call, [
            create("write", ["i64"], "i64", body, effects=[], capabilities=CAPS),
            create("handler", ["i64"], "i64", ["call", "$write", ["add", a, 1]],
                   effects=[], capabilities=CAPS),
            create("writer", ["i64"], "i64", ["let", ["emit_text", "OK"], a], effects=["output"]),
            create("serve", [], "i64", ["call", "$writer", ["byte", 0]], effects=["input", "output"]),
            create("unrelated", [], "i64", 0, effects=[]),
        ])
        subject = ids["handler"]

        def ask(post, **options):
            return call("verify_behavior", id=subject, request={"ensures": post}, **options)

        result = ask(proof)
        assert result["status"] == "proven" and result["functions"] == 2, result
        assert result["boundary"] == "arbitrary_typed_replies" and result["external_sites"] == 2
        assert call("verify_behavior", id=subject, request=guide["request"])["status"] == "proven"
        scenario = call("verify_behavior", id=subject, request=dict(question, covers=success))
        assert scenario["status"] == "proven" and scenario["covered"]
        never = call("verify_behavior", id=subject, request=dict(question, covers=["eq", RESULT, 999]))
        assert never["status"] == "disproven" and not never["covered"]
        assert call("explain", query="verify_behavior", id=subject,
                    request=question)["cache_status"] == "current"
        warm = ask(proof)
        assert warm["artifact"] == result["artifact"] and not warm["stats"]["query_executions"]
        # The answer must not depend on unrelated edits or later graph revisions.
        publish(call, [{"op": "graph.mutate", "args": {"id": ids["unrelated"], "body": 1}}])
        assert ask(proof)["stats"]["solver_checks"] == 0
        # A reply need not occur. Eagerly selecting a missing observation fails definedness.
        missing = ask(["eq", ["call_result", LOG, 0], ["call_result", LOG, 0]])
        assert missing["status"] == "disproven"
        witness = missing["counterexample"]
        assert witness["actual"] == 503 and len(witness["replay"]["calls"]) == 1
        assert call("execute", id=subject, args=witness["args"], replay=witness["replay"])["result"] == 503
        arbitrary = ask(["ne", ["call_result", STORE, 0], True])
        assert arbitrary["status"] == "disproven"
        example = arbitrary["counterexample"]
        assert example["canonical"] and example["actual"] == 303
        assert call("execute", id=subject, args=example["args"], replay=example["replay"])["result"] == 303
        for bad in [["call_result", "other", 0], ["call_result", STORE, 256],
                    ["eq", ["call_arg", LOG, 0, 1], 0], ["eq", ["call_count", STORE], ["arg", 1]],
                    ["call_result", STORE, 0, 1], ["eq", ["call_order", LOG, -1], 0]]:
            ask(bad, error=True)
        for req in [{}, {"ensures": True, "fake": True}]:
            call("verify_behavior", id=subject, request=req, error=True)
        assert call("verify_behavior", id=subject, request={
            "requires": False, "ensures": False})["status"] == "unsupported"
        # Inputs and output streams follow actual callee order and byte guards.
        req = {"ensures": ["and", ["eq", RESULT, ["byte", 0]],
                          ["and", ["eq", ["output_length"], 2], ["eq", ["output_byte", 1], 75]]]}
        failed = call("verify_behavior", id=ids["serve"], request=req)
        assert failed["counterexample"]["input_length"] == 0, failed
        req["requires"] = ["gt", ["input_length"], 0]
        assert call("verify_behavior", id=ids["serve"], request=req)["status"] == "proven"
        # Distinct repeated invocations must have independent replies.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["write"], body=["if", ["external", STORE, a],
             ["if", ["external", STORE, a], 303, 503], 303])
        changed = ask(["if", ["eq", counter, 2],
                       ["eq", ["call_result", STORE, 0], ["call_result", STORE, 1]], True], tx=tx)
        assert changed["status"] == "disproven", changed
        assert [c["result"] for c in changed["counterexample"]["replay"]["calls"]] == [True, False]
        broken = ask(proof, tx=tx)
        assert broken["status"] == "disproven" and broken["key"] != result["key"]
        assert broken["closure"] != result["closure"] and broken["statement"] == result["statement"]
        call("abort", tx=tx)
    policy = root / "approved.json"
    policy.write_text(json.dumps({"format": "graphc.policy/2", "require": [], "analyses": [
        {"id": subject, "op": "graph.verify_behavior", "request": question}]}))
    with Client(mcp, db, *flags, "--policy-file", policy) as agent:
        call = agent.call
        assert call("verify")["analysis_checks"] == 1
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["write"], body=303)
        denied = call("commit", tx=tx, error=True)["diagnostics"][0]
        assert denied["error"] == "analysis_failed" and denied["status"] == "disproven", denied
        call("abort", tx=tx)
    with Client(mcp, db, "--no-cache") as agent:
        fresh = agent.call("verify_behavior", id=subject, request=question)
        assert fresh["stats"]["solver_checks"] > 0 and not fresh["stats"]["query_reused"]
        assert {k:v for k,v in fresh.items() if k != "stats"} == {k:v for k,v in warm.items() if k != "stats"}

    app = root / "app"
    app.mkdir()
    with Client(mcp, None, "--project", app, *flags) as agent:
        call = agent.call
        call("app_init", template="command", checked=True)
        path = app / "graphc.app.json"
        config = json.loads(path.read_text())
        claims = config["obligations"]["behavior"] = {
            "answer": {"request": {"ensures": ["eq", RESULT, 42]}},
            "component": {"id": "$helper", "request": {"ensures": ["eq", RESULT, ["add", a, 1]]}}}
        source = app / "graph.json"
        changes = json.loads(source.read_text())
        payload = changes["changes"][0]["args"]["payload"]
        payload["effects"] = []
        payload["body"] = ["call", "$helper", 41]
        helper = create("helper", ["i64"], "i64", ["add", a, 1], effects=[])
        changes["changes"].append(helper)
        tests = app / "tests.json"
        fixtures = json.loads(tests.read_text())
        fixtures["changes"].append({"op":"graph.add_test","args":{
            "subject":"$helper","args":[41],"expected":42}})
        tests.write_text(json.dumps(fixtures))

        def write():
            path.write_text(json.dumps(config))
            source.write_text(json.dumps(changes))

        write()
        summary = call("app_obligations")
        checks = summary["semantic_obligations"]["behavior"]
        assert checks["answer"]["scope"] == "entry" and checks["component"]["scope"] == "component"
        assert checks["component"]["path"] == [summary["entry"], checks["component"]["subject"]]
        assert call("app_test")["behavior_checks"] == 2
        review = call("app_preview")["review"]
        assert call("app_build", if_review=review)["behavior_checks"] == 2
        assert call("app_build", locked=True)["semantic_obligations"]["behavior"] == checks
        # Both tests continue to pass. The component law still rejects this edit.
        helper["args"]["payload"]["body"] = 42
        write()
        failed = call("app_obligations", locked=True, error=True)
        assert not failed["written"] and failed["diagnostic"]["error"] == "behavior_failed", failed
        assert failed["outstanding"][0]["claim"] == "component"
        witness = failed["outstanding"][0]["counterexample"]
        assert witness["actual"] == 42 and witness["args"] == [0]
        assert call("app_test", locked=True, error=True)["error"] == "behavior_failed"
        assert call("app_build", locked=True, error=True)["error"] == "behavior_failed"
        payload["body"] = 42
        write()
        failed = call("app_obligations", error=True)
        assert failed["diagnostic"]["error"] == "obligation_policy"
        del claims["component"]
        write()
        active = call("app_preview", locked=True)
        claims["answer"]["request"]["ensures"] = True
        write()
        assert call("app_build", locked=True, if_review=active["review"], error=True)["error"] == "conflict"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve(), Path(work))
