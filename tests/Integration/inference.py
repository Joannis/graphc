"""Induce total contracts and factor out a shared parameter without trusting a sample."""
import argparse
import tempfile
from pathlib import Path

from semantic_library import ARG, FLAGS, OUT, Client, claim, create, function, request, uid, unit


def formula(n):
    return ["add", ["mul", ARG, n], n]


def family(client):
    call = client.call
    tx = call("begin")["tx"]
    changes = []
    for key, n in (("third", 3), ("fifth", 5)):
        changes.extend([function(key, formula(n)), claim(key, True, ["eq", OUT, formula(n)]),
                        unit(key, 2, 3 * n)])
    call("batch", tx=tx, changes=changes)
    missing = request(client, "find_missing_capabilities",
                      dict(input="i64", output="i64", properties=["scale_and_bias"]), tx=tx)
    found, = missing["items"]
    assert found["occurrences"] == 2 and len(found["generalize"]) == 2
    return tx, found["subjects"]


def abstract(client, tx, subjects, **opts):
    return client.call("generalize", tx=tx, request=dict(subjects=subjects, **opts))


def cases(client):
    tx, subjects = family(client)
    call = client.call
    lift = abstract(client, tx, subjects)
    assert lift["status"] == "verified" and len(lift["changes"]) == 4, lift
    assert lift["parameters"] == 1 and lift["sites"] == 2
    assert lift["bindings"][uid("third")]["args"] == [3]
    assert lift["bindings"][uid("fifth")]["args"] == [5]
    assert len(lift["equivalences"]) == 2 and all(x["ok"] for x in lift["equivalences"])
    assert lift["adequacy"]["status"] == "determinate" and lift["review_required"]
    assert all(step["op"] == "graph.create" for step in lift["changes"])
    # Old caller contracts cannot suddenly assume a new helper.
    blocked = abstract(client, tx, subjects, replace=True)
    assert blocked["status"] == "unresolved" and not blocked["changes"]
    assert blocked["rejection"]["code"] == "unsupported"
    linked = abstract(client, tx, subjects, replace=True, bind_contracts=True)
    assert linked["status"] == "verified" and linked["bound_contracts"] == 2
    assert linked["authority"] == "specification" and linked["authorized"]
    assert linked["entry"] == lift["entry"] and linked["contract"] == lift["contract"]
    for key, n in (("third", 3), ("fifth", 5)):
        edit, = [step["args"] for step in linked["changes"]
                 if step["args"]["id"] == uid(key + "/contract")]
        assert edit["if_revision"] and edit["payload"]["contract"] == dict(
            requires=True, ensures=["eq", OUT, formula(n)], assumptions=[lift["contract"]])
    warm = abstract(client, tx, list(reversed(subjects)), replace=True, bind_contracts=True)
    for key in ("entry", "candidate", "changes", "equivalences", "evidence", "adequacy"):
        assert warm[key] == linked[key]
    assert not warm["stats"]["test_executions"] and not warm["stats"]["solver_checks"]
    assert not warm["equivalence_stats"]["solver_checks"]
    # Hold the behavior unchanged even in a session with specification access.
    mismatch = abstract(client, tx, subjects, intent=["eq", OUT, 0])
    assert mismatch["rejection"] == "violates_intent" and not mismatch["changes"]
    assert mismatch["intent_counterexample"]["result"] != 0
    call("mutate", tx=tx, id=uid("third"), body=["sub", ARG, 4])
    invalid = abstract(client, tx, subjects)
    assert invalid["rejection"]["error"] == "pattern" and not invalid["changes"]
    assert call("batch", tx=tx, changes=linked["changes"], error=True)["error"] == "conflict"
    call("abort", tx=tx)
    return linked


def relations(call):
    tx = call("begin")["tx"]
    function_id = uid("sample")
    call("batch", tx=tx, changes=[function("sample", ["add", ["mul", ARG, ARG], 1])])

    def infer(**request):
        return call("synthesize_spec", tx=tx, id=function_id, request=request)

    fit = infer(intent=["eq", OUT, ["add", 1, ["mul", ARG, ARG]]])
    assert fit["status"] == "verified" and fit["observations"] == 6
    assert fit["evidence"][0]["status"] == "proven"
    call("batch", tx=tx, changes=fit["changes"])
    assert infer()["status"] == "already_proven"
    call("abort", tx=tx)
    tx = call("begin")["tx"]
    call("batch", tx=tx, changes=[function("sample", ["if", ["eq", ARG, 42], 0, ARG])])
    false_fit = infer()
    assert false_fit["status"] == "unresolved" and not false_fit["changes"]
    assert false_fit["witnesses"][0]["args"] == [42], false_fit
    for invalid in (["div", ARG, ARG], ["assert", ["lt", ARG, 0], ARG]):
        call("mutate", tx=tx, id=function_id, body=invalid)
        assert not infer()["changes"]
    call("mutate", tx=tx, id=function_id, body=["add", ARG, 2**63 - 1])
    assert infer()["status"] == "verified"
    call("batch", tx=tx, changes=[create("flags", "function", dict(
        interface=dict(params=["bool", "bool"], result="bool"), effects=[],
        body=["ne", ARG, ["arg", 1]]))])
    flags = call("synthesize_spec", tx=tx, id=uid("flags"))
    assert flags["status"] == "verified" and flags["ensures"][2][0] == "ne"
    call("abort", tx=tx)


def flags_family(client):
    call = client.call
    tx = call("begin")["tx"]
    changes = []
    for key, value in (("normal", False), ("invert", True)):
        changes += [create(key, "function", dict(interface=dict(params=["bool"], result="bool"),
                                                effects=[], body=["ne", ARG, value])),
                    unit(key, True, not value)]
    call("batch", tx=tx, changes=changes)
    missing = request(client, "find_missing_capabilities",
                      dict(input="bool", output="bool"), tx=tx)
    found, = missing["items"]
    assert found["generalize"][0]["type"] == "bool"
    result = abstract(client, tx, found["subjects"])
    assert result["status"] == "verified" and result["parameters"] == 1
    call("abort", tx=tx)


def run(binary, db):
    with Client(binary, db, *FLAGS) as agent:
        relations(agent.call)
        flags_family(agent)
        known = cases(agent)
    with Client(binary, db, *FLAGS, "--no-cache") as cold:
        tx, subjects = family(cold)
        fresh = abstract(cold, tx, subjects, replace=True, bind_contracts=True)
        for key in ("entry", "candidate", "changes", "equivalences", "evidence", "adequacy"):
            assert fresh[key] == known[key], key
        assert fresh["stats"]["solver_checks"] and fresh["stats"]["test_executions"]
        assert fresh["equivalence_stats"]["solver_checks"]
        cold.call("batch", tx=tx, changes=fresh["changes"])
        assert cold.call("commit", tx=tx)["ok"]
    with Client(binary, db, *FLAGS) as agent:
        assert agent.call("execute", id=known["entry"], args=[7, 9])["result"] == 72
        assert agent.call("execute", id=uid("fifth"), args=[-5])["result"] == -20
        assert agent.call("verify")["ok"]
        # The inferred proof and new fixtures are ordinary reusable library evidence.
        candidate = request(agent, "propose", dict(subject=known["entry"],
                            description=dict(key="math.shift_scale", description="Scale x plus one")))
        assert candidate["accepted"], candidate


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve() / "graph-mcp", Path(work) / "inference.sqlite")
