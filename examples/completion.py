#!/usr/bin/env python3
"""Build a completion tracker, verify it under faults and update it while running."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from agent import Client


EVENT, OLD, RESULT = ["arg", 0], ["arg", 1], ["result"]
BOTH = ["literal", "u8", 3]
EXACT = ["eq", RESULT, ["bit_or", OLD, EVENT]]


def node(name, kind, payload):
    return {"op": "graph.create", "args": {
        "kind": kind, "id": "$" + name, "name": name, "payload": payload}}


def function(name, params, result, body):
    return node(name, "function", {
        "interface": {"params": params, "result": result}, "body": body, "effects": []})


def tracker(action):
    # Job 1 sets the low bit, job 2 the next one. Repeated reports are legal.
    disk = {"array": "u8", "length": 1}
    action["variant"]["write"]["value"] = "u8"
    update = ["call", "$merge", EVENT, ["at", OLD, 0]]
    write = ["variant", action, "write", {"index": 0, "value": update}]
    sync = ["variant", action, "sync", {}]
    ack = ["variant", action, "ack", {}]
    ready = ["eq", ["bit_and", ["local", 0], BOTH], BOTH]
    transition = ["let", ["call", "$merge", EVENT, OLD],
                  ["record", {"state": ["local", 0], "action": ready}]]
    return [
        function("merge", ["u8", "u8"], "u8", ["bit_or", EVENT, OLD]),
        function("reference", ["u8", "u8"], "u8", ["bit_or", OLD, EVENT]),
        node("exact", "contract", {"subject": "$merge", "contract": {
            "requires": True, "ensures": EXACT, "assumptions": []}}),
        function("step", ["u8", "u8"], {"record": {"state": "u8", "action": "bool"}}, transition),
        function("observe", [disk], "u8", ["at", EVENT, 0]),
        function("persist", ["u8", disk], {"array": action, "length": 3},
                 ["array", write, sync, ack]),
    ]


def publish(call, changes):
    tx = call("begin")["tx"]
    plan = call("preview", tx=tx, changes=changes)
    call("stage_review", tx=tx, review=plan["review"])
    call("commit", tx=tx)
    return plan.get("refs", {})


def models(ids):
    # Check loss and replica agreement in two separately bounded models.
    ref = ids["reference"]
    return {
        "translation": ("validate_translation", "step", {}),
        "progress": ("verify_temporal", "step", {
            "initial": 0, "events": [1, 2], "fair_events": [1, 2],
            "eventually": ["eq", EVENT, BOTH],
            "transition": ["eq", ["field", RESULT, "state"], ["bit_or", OLD, EVENT]]}),
        "retries": ("verify_distributed", "merge", {
            "initial": 0, "messages": [1, 2], "attempts": 2, "max_losses": 1,
            "consistency": "convergent", "specification": ref}),
        "replicas": ("verify_distributed", "merge", {
            "initial": 0, "peers": [0], "messages": [1, 2], "attempts": 1,
            "consistency": "convergent", "specification": ref}),
        "durability": ("verify_crash_consistency", "persist", {
            "initial": [0], "requests": [1, 2], "repeat": True, "atomic_bytes": 1,
            "observe": ids["observe"], "specification": ref}),
    }


def verify(call, ids, rules=None):
    artifacts = {}
    for name, (method, subject, request) in models(ids).items():
        result = call(method, id=ids[subject], request=request)
        if result["status"] != "proven":
            raise RuntimeError(f"{name} unresolved: {result}")
        artifacts[name] = result["artifact"]
        if rules is not None:
            rule = {"op": "graph." + method, "id": ids[subject], "request": request}
            # A change in the reference or observer requires a new review.
            pins = {k: result[k] for k in ("specification", "observe") if k in request}
            if pins:
                rule["references"] = pins
            rules.append(rule)
    return artifacts


def review_policy(call, ids):
    exact = ids["exact"]
    rules = [{"op": "graph.adequacy", "id": exact, "request": {"intent": EXACT}},
             {"op": "graph.certificate", "id": exact}]
    artifacts = verify(call, ids, rules)
    policy = {"format": "graphc.policy/2", "require": [],
              "pins": {exact: call("query", id=exact, fields=[])["revision"]},
              "analyses": rules}
    return policy, artifacts


def try_faults(call, ids):
    cases = models(ids)
    # Dropping an earlier completion passes a weak 'include this report' test.
    weak = ["eq", ["bit_and", RESULT, EVENT], EVENT]
    gap = call("adequacy", id=ids["merge"], request={"ensures": weak, "intent": EXACT})
    assert gap["status"] == "violates_intent"
    witness = gap["checks"]["implies_intent"]["counterexample"]
    exact = call("adequacy", id=ids["exact"])
    assert exact["status"] == "determinate"
    x, y = witness["args"]
    assert witness["result"] & x == x and witness["result"] != (x | y)
    # Interrupting an acknowledged write before its barrier can lose the bit.
    tx = call("begin")["tx"]
    plan = call("query", id=ids["persist"], fields=["payload"])["payload"]["body"]
    plan[2], plan[3] = plan[3], plan[2]
    call("mutate", tx=tx, id=ids["persist"], body=plan)
    op, key, req = cases["durability"]
    crash = call(op, tx=tx, id=ids[key], request=req)
    assert crash["status"] == "disproven" and crash["reason"] == "invalid_recovery"
    call("abort", tx=tx)
    # XOR drops a previously set bit on duplicate delivery. Discard this draft.
    tx = call("begin")["tx"]
    call("mutate", tx=tx, id=ids["merge"], body=["bit_xor", EVENT, OLD])
    op, key, req = cases["retries"]
    retry = call(op, tx=tx, id=ids[key], request=req)
    assert retry["status"] == "disproven" and retry["reason"] == "duplicate_effect"
    call("abort", tx=tx)
    return {"permitted_by_weak_contract": witness, "early_ack": crash["reason"],
            "xor_on_retry": retry["reason"]}


def pins(live):
    return {k: live[k] for k in ("instance", "generation", "sequence")}


def run(*args):
    return json.loads(subprocess.check_output(args, timeout=60))


def demonstrate(tools, work, browser):
    db = work / "tracker.sqlite"
    proof = work / "exact.json"
    mcp, cli = tools / "graph-mcp", tools / "graphc"
    with Client(mcp, db, "--allow-spec-changes") as session:
        call = session.call
        action = call("describe", topic="crash_consistency")["action"]
        ids = publish(call, tracker(action))
        faults = try_faults(call, ids)
        policy, before = review_policy(call, ids)
    policy_file = work / "policy.json"
    policy_file.write_text(json.dumps(policy, indent=2) + "\n")
    with Client(mcp, db, "--policy-file", policy_file) as session:
        call = session.call
        old = call("certificate", id=ids["exact"], request={"mode": "export"})

        # Change the implementation but preserve its contract and the active state.
        first = call("live_start", id=ids["step"], state=0)
        one = call("live_step", **pins(first), event=1)
        assert first["analysis_checks"] == 7 and one["state"] == 1 and not one["action"]
        publish(call, [{"op": "graph.mutate", "args": {
            "id": ids["merge"], "body": ["bit_or", OLD, EVENT]}}])
        after = verify(call, ids)
        assert all(before[k] != after[k] for k in after)
        old_check = call("check_certificate", id=ids["exact"],
                         request={"certificate": old["certificate"]})
        assert old_check["status"] == "rejected"
        preview = call("reload", **pins(one), preview=True)
        changed = call("reload", **pins(one), if_review=preview["review"])
        assert changed["state"] == 1 and changed["generation"] == 2
        two = call("live_step", **pins(changed), event=2)
        assert two["state"] == 3 and two["action"]
        call("live_stop", **pins(two))

        # Pin the intended theorem from the reviewed graph before exporting.
        pin = call("certificate", id=ids["exact"], request={"mode": "pin"})["theorem"]
        assert pin != old["theorem"]
        proof_result = call("certificate", id=ids["exact"])
        assert proof_result["status"] == "proven"
        warm = call("certificate", id=ids["exact"])
        assert warm["stats"]["query_executions"] == 0
    with Client(mcp, db, "--no-cache", "--policy-file", policy_file) as session:
        fresh = verify(session.call, ids)
        assert fresh == after
    issued = run(cli, "certificate", db, ids["exact"], proof)
    checked = run(tools / "graph-proof", proof, "--expect", pin)
    assert checked["status"] == "proven" and checked["digest"] == issued["digest"]
    if browser:
        # CPU IR validation cannot authorize a different backend. The browser
        # export is a separate, explicitly requested demonstration.
        run(cli, "build", db, "--root", ids["step"], "--wasm", work / "browser")
    return {"ids": ids, "rejected": faults, "verified_artifacts": after,
            "live_states": [first["state"], one["state"], changed["state"], two["state"]],
            "theorem": pin, "detached_check": checked["status"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--output", type=Path, help="new directory for the store and proof")
    parser.add_argument("--browser", action="store_true", help="also export a WebAssembly page")
    args = parser.parse_args()
    if args.browser and not args.output:
        parser.error("--browser requires --output")
    if args.output:
        args.output.mkdir()
        report = demonstrate(args.bin.resolve(), args.output.resolve(), args.browser)
    else:
        with tempfile.TemporaryDirectory() as work:
            report = demonstrate(args.bin.resolve(), Path(work), False)
    print(json.dumps(report, indent=2))
