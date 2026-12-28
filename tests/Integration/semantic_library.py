"""Run the semantic standard library demonstrations through the public MCP interface."""

import argparse
import json
import platform
import subprocess
import sys
import tempfile
import time
import uuid
from itertools import permutations, product
from pathlib import Path

EXAMPLES = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(EXAMPLES))
from agent import Client

SPEC = "--allow-spec-changes"
FLAGS = ("--structured-only", "--jobs", "2", SPEC)
LAW = ["sorted", "permutation"]
VECTOR = {"array": "i32", "length": 3}
TAGGED = {"array": {"record": {"key": "i32", "tag": "i32"}}, "length": 3}
SORT = {
    "input": VECTOR,
    "output": VECTOR,
    "effects": [],
    "ensures": LAW,
    "constraints": {"allocations": 0},
    "evidence": ["formal_proof"],
}
SUM = {
    "input": {"array": "i32", "length": 4},
    "output": "i32",
    "effects": "pure",
    "properties": ["modular_sum"],
    "constraints": {"numeric": "i32_modular", "maximum_allocations": 0},
}
READ = {
    "params": ["i64", "i64"],
    "requires": ["and", ["eq", ["arg", 0], 0], ["eq", ["arg", 1], 256]],
    "output": {"record": {"id": "i64", "name": "string"}},
    "effects": ["filesystem.read", "process.spawn", "memory.read", "memory.write", "heap.allocate"],
    "required_effects": ["filesystem.read"],
    "external": "live",
    "trust_external": True,
}


def command(*args):
    return json.loads(subprocess.check_output(args, timeout=180))


def install(cli, database, root):
    config = root / "sources.json"
    command(cli, "stdlib", "build", root / "index", "--config", config, "--jobs", "2")
    result = command(
        cli,
        "package",
        "install",
        database,
        "--manifest",
        EXAMPLES / "stdlib" / "all.json",
        "--packages",
        config,
        SPEC,
        "--policy",
        "tested",
        "--jobs",
        "2",
    )
    assert result["verification"]["ok"] and result["verification"]["stats"]["external_calls"] == 0
    upgrade = package_reuse(cli.parent / "graph-mcp", root / "consumer.sqlite", config)
    config.unlink()
    return result["verification"]["obligations"], upgrade


def request(client, method, data=None, **args):
    return client.call("stdlib." + method, request=data or {}, **args)


def reasons(item):
    return {reason["code"] for reason in item["reasons"]}


def uid(label):
    return str(uuid.uuid5(uuid.NAMESPACE_URL, "graphc.examples.semantic/" + label))


def create(key, kind, payload):
    return {"op": "graph.create", "args": {"id": uid(key), "kind": kind, "payload": payload}}


def function(key, body):
    return create(
        key,
        "function",
        {"interface": {"params": ["i64"], "result": "i64"}, "effects": [], "body": body},
    )


def check_order(client, variants):
    """Compare the two strategies to an independent stable sort in the test driver."""
    trials = [
        [[{"key": key, "tag": tag} for tag, key in zip(tags, keys, strict=True)]]
        for tags in permutations([-1, 0, 1])
        for keys in product([-(2**31), -1, 0, 1, 2**31 - 1], repeat=3)
    ]
    changes = {}
    for strategy, implementation in variants.items():
        unstable = 0
        for offset in range(0, len(trials), 250):
            batch = trials[offset : offset + 250]
            checked = client.call("execute", id=implementation["subject"], inputs=batch)
            assert checked["stats"]["jit_links"] == 1
            for (row,), actual in zip(batch, checked["results"], strict=True):
                expected = sorted(row, key=lambda item: item["key"])
                assert [v["key"] for v in expected] == [v["key"] for v in actual]
                assert sorted(row, key=lambda x: x["tag"]) == sorted(actual, key=lambda x: x["tag"])
                unstable += actual != expected
        changes[strategy] = unstable
    assert changes["insertion"] == 0 and changes["exchange"] > 0
    return {"cases_per_strategy": len(trials), "equal_key_reorderings": changes}


def discovery(client):
    """A and E. Use no capability, package, function or algorithm names in the requests."""
    catalog = {
        tool["name"]: tool["inputSchema"]["properties"]
        for tool in client.rpc("tools/list", {})["tools"]
    }
    fields = catalog["stdlib.compose"]
    assert "items" not in fields["params"] and "type patterns" in fields["params"]["description"]
    assert fields["requests"]["items"] == {"$ref": "#/properties/request"}
    assert fields["request"]["properties"]["depth"]["maximum"] == 8
    assert catalog["stdlib.get_evidence"]["request"]["properties"]["verify"]["default"] is False
    guide = client.call("describe", topic="stdlib")
    assert "stdlib.find" in guide["operations"]
    counts = request(client, "coverage", {"gap": "contract"}, limit=1)
    assert counts["stats"]["query_executions"] == 0
    assert counts["counts"]["specified"] + counts["total"] == counts["counts"]["exports"]
    assert counts["counts"]["specified"] == counts["counts"]["proven"]
    assert counts["counts"]["tested"] == counts["counts"]["exports"]
    assert counts["packages"]["std.math"]["version"] == "2.4.0"
    assert counts["packages"]["std.math"]["proven"] == 14
    assert counts["packages"]["std.time"]["proven"] == 8
    ordered = request(client, "coverage", {"capability": "collection.is_sorted"})
    assert ordered["total"] == 1 and ordered["items"][0]["proven"]
    sample = request(client, "coverage", {"gap": "external"}, limit=2)
    assert sample["total"] > 2 and all(r["external"] for r in sample["items"])
    assert request(client, "find", guide["example"])["total"] == 2
    natural = request(
        client, "search", {"text": "transform an unordered collection into an ordered permutation"}
    )
    assert natural["items"][0]["key"] == "collection.sort"
    assert natural["stats"]["query_executions"] == 0 and natural["stats"]["query_reused"] == 0
    assert "records" not in natural["items"][0]
    decoder = request(client, "search", {"text": "checked hexadecimal decoder"})
    assert decoder["items"][0]["key"] == "encoding.hex_decode_checked"
    words = request(client, "select_implementation", {"text": "ordered permutation"})
    assert words["selected"] is None
    assert "typed_requirements_needed" in reasons(words["excluded"][0])
    found = client.call("stdlib.find", **SORT, verbose=True)
    assert found["total"] == 2, found
    assert {s["strategy"] for s in found["items"]} == {"exchange", "insertion"}
    assert all(s["checks"]["contract"]["status"] == "compatible" for s in found["items"])
    assert all(s["compatibility_scope"] == "checked_contract" for s in found["items"])
    assert all(s["resources"]["allocations"]["upper"] == 0 for s in found["items"])
    assert all(s["resources"]["latency"]["basis"] == "unknown" for s in found["items"])
    source = client.call("history")["head"]
    ambiguous = client.call("workflow", intent="discover", snapshot=source,
                            request={"semantic": SORT})
    assert ambiguous["status"] == "ambiguous", ambiguous
    for implementation in found["items"]:
        matched = client.call("workflow", intent="discover", snapshot=source,
                              id=implementation["subject"], request={"semantic": SORT})
        assert matched["status"] == "reused" and matched["id"] == implementation["subject"], matched
        assert matched["evidence"] == "checked_contract", matched
    warm = request(client, "find", SORT, verbose=True)
    assert found["items"] == warm["items"]
    assert warm["stats"]["solver_checks"] == warm["stats"]["test_executions"] == 0
    assert warm["stats"]["queries"]["contract_implication"]["reused"] == 2
    assert warm["stats"]["queries"]["verify_contract"]["reused"] == 2
    # Equal scalar values are indistinguishable in a permutation. A stable
    # reference still excludes replacements lacking that variant guarantee.
    variants = {row["strategy"]: row["id"] for row in found["items"]}
    scalar_order = request(
        client, "compare_implementations", {"ids": [variants["insertion"], variants["exchange"]]}
    )
    assert scalar_order["replacement"]["status"] == "incompatible"
    assert "stability_not_offered" in reasons(scalar_order["replacement"])
    assert scalar_order["reverse"]["status"] == "compatible"
    assert scalar_order["guarantees"]["weakened"] == ["stable"]
    generic = {"array": {"var": "T", "requires": "TotallyOrdered"}, "length": "$N"}
    scalar = request(
        client, "find", dict(SORT, input=generic, output={"array": "$T", "length": "$N"})
    )
    assert scalar["total"] == 4 and {m["bindings"]["T"] for m in scalar["items"]} == {"i32", "i64"}
    assert all(m["bindings"]["N"] == 3 for m in scalar["items"])
    sized = {"array": "$T", "length": {"var": "N", "min": 3, "max": 3}}
    assert request(client, "find", dict(SORT, input=sized, output=VECTOR))["total"] == 2
    sized["length"]["min"] = 4
    assert request(client, "find", dict(SORT, input=sized, output=VECTOR))["total"] == 0
    assert not request(
        client, "find", {"params": ["$T", "$T"], "output": {"array": "$T", "length": "$T"}}
    )["total"]
    query = dict(SORT, input=TAGGED, output=TAGGED)
    unrelated = {"array": {"record": {"var": "i32"}}, "length": 3}
    assert request(client, "find", dict(query, input=unrelated))["total"] == 0
    fields = {"array": {"record": {"key": {"var": "K"}, "tag": "$K"}}, "length": 3}
    named = request(client, "find", dict(query, input=fields))
    assert named["total"] == 2 and all(r["bindings"] == {"K": "i32"} for r in named["items"])
    rows = request(client, "find", query)["items"]
    by_strategy = {row["strategy"]: row for row in rows}
    order = check_order(client, by_strategy)
    previous, stable = by_strategy["exchange"], by_strategy["insertion"]
    comparison = request(client, "compare_implementations", {"ids": [previous["id"], stable["id"]]})
    assert comparison["replacement"]["status"] == "compatible", comparison
    assert comparison["reverse"]["status"] == "incompatible", comparison
    assert comparison["guarantees"]["strengthened"] == ["stable"]
    assert set(LAW) <= set(comparison["guarantees"]["preserved"])
    strict = dict(
        query, constraints={"stable": True}, evidence_policy={"ordering_correctness": "proven"}
    )
    selected = request(client, "select_implementation", strict)
    assert selected["total"] == 1 and selected["selected"]["id"] == stable["id"]
    key = stable["capability"]
    page = request(client, "get_implementations", {"id": key}, limit=2)
    assert page["total"] >= 7 and page["next"] == 2
    page2 = request(client, "get_implementations", {"id": key}, offset=page["next"], limit=2)
    assert not {s["id"] for s in page["items"]}.intersection(s["id"] for s in page2["items"])
    description = request(client, "describe", {"id": stable["id"]}, verbose=True)["items"][0]
    assert len({ref["id"] for ref in description["records"]}) == 5
    assert all(len(ref["revision"]) == 64 for ref in description["records"])
    contract = request(client, "get_contract", {"id": stable["specification"]})["items"][0]
    assert contract["contract"]["requires"] and contract["contract"]["ensures"][0] == "and"
    proofs = request(client, "get_evidence", {"id": stable["evidence"]}, verbose=True)["items"][0]
    assert proofs["subject"] == stable["subject"]
    assert {p["method"] for p in proofs["records"]} == {"formal_proof", "unit", "property"}
    assert {p["status"] for p in proofs["records"]} == {"proven", "passed"}
    assert all(p["artifact"] and p["key"] and p["environment_details"] for p in proofs["records"])
    one = proofs["records"][0]
    specific = request(client, "get_evidence", {"id": one["obligation"]})["items"][0]["records"]
    assert len(specific) == 1 and specific[0]["artifact"] == one["artifact"]
    limits = request(client, "get_assumptions", {"id": stable["applicability"]})["items"][0]
    assert limits["applicability"]["external"] is None
    status = request(client, "check_compatibility", dict(strict, id=previous["id"]))["items"][0]
    assert status["status"] == "incompatible" and "stability_not_offered" in reasons(status)
    numeric = dict(SUM, constraints={"numeric": "floating_point"})
    # The first four cases have known satisfiable contracts. Each remaining
    # one must be refused even if the retrieval text is a perfect match.
    matrix = [
        (SORT, True),
        (strict, True),
        (dict(SUM, target="arm64"), True),
        (dict(SUM, target="x86_64"), True),
        (dict(SUM, target="cuda"), False),
        (numeric, False),
        (dict(SORT, constraints={"maximum_latency_ns": 10}), False),
        (dict(SORT, properties=["unmodeled_algebraic_law"]), False),
        (dict(strict, id=previous["id"]), False),
        (dict(READ, effects=[]), False),
        (
            dict(
                SUM,
                evidence=["unit"],
                target="x86_64-pc-linux-gnu"
                if sys.platform == "darwin"
                else "arm64-apple-macosx14.0.0",
            ),
            False,
        ),
        (dict(SORT, text="ordered permutation", evidence=["security_analysis"]), False),
    ]
    predictions = []
    for pos in range(0, len(matrix), 6):
        result = client.call(
            "stdlib.select_implementation", requests=[q for q, _ in matrix[pos : pos + 6]]
        )
        predictions.extend(bool(row["selected"]) for row in result["results"])
    assert predictions == [expected for _, expected in matrix], predictions
    budget = request(
        client,
        "explain_selection",
        dict(SORT, id=found["items"][0]["id"], constraints={"energy": 0}),
    )
    assert not budget["selected"] and "resource_bound_unknown" in reasons(budget["items"][0])
    effects = request(client, "check_compatibility", {"capability": "io.read_at", "effects": []})[
        "items"
    ][0]
    assert effects["status"] == "incompatible" and "forbidden_effect" in reasons(effects)
    assert request(client, "estimate_resources", {"id": stable["id"]})["items"][0]["resources"][
        "stack"
    ] == {"basis": "unknown"}
    assert (
        client.call("stdlib.find", request={"made_up_requirement": True}, error=True)["error"]
        == "field"
    )
    return {
        "tagged_sort": order,
        "matrix": len(matrix),
        "resolved": sum(predictions),
        "rejected": len(matrix) - sum(predictions),
        "correct": sum(p == expected for p, (_, expected) in zip(predictions, matrix, strict=True)),
        "false_positives": sum(
            p and not expected for p, (_, expected) in zip(predictions, matrix, strict=True)
        ),
    }


def published_guarantees(client):
    """Prove a contract through a dependency using only a pinned public premise."""
    catalog = {row["name"]: row for row in client.call("packages", verbose=True)["items"]}
    assert len(catalog) == 11 and all(row["direct"] for row in catalog.values())

    def claim(key):
        response = request(
            client, "get_evidence", {"capability": key, "target": "native"}, verbose=True
        )
        assert response["stats"]["query_executions"] == 0
        proofs = [
            item for item in response["items"][0]["records"] if item["method"] == "formal_proof"
        ]
        assert len(proofs) == 1 and proofs[0]["status"] == "proven"
        return proofs[0]

    for leaf, parent in [("checked_add", "after"), ("checked_sub", "between")]:
        premise = claim("math." + leaf)
        consumer = claim("time." + parent)
        assert consumer["statement"]["contract"]["assumptions"] == [premise["obligation"]]
        links = catalog["std.time"]["imports"]
        assert links[premise["obligation"]] == links[catalog["std.math"]["exports"][leaf]]
    for expected in [12, 13]:
        hypothesis = {
            "id": claim("time.after")["obligation"],
            "requires": ["and", ["eq", ARG, 5], ["eq", ["arg", 1], 7]],
            "ensures": ["eq", OUT, expected],
            "retain": True,
        }
        obtained = request(client, "get_counterexamples", hypothesis)["items"][0]
        checked = obtained["challenges"][0]
        assert checked["premises"] == [claim("math.checked_add")["obligation"]]
        assert checked["status"] == ("proven" if expected == 12 else "unknown")
        # A summary model alone cannot supply a concrete counterexample.
        if expected != 12:
            assert checked["details"]["counterexample"]["abstract"]
        assert not obtained["changes"]
    for key in ["io.page_size", "string.scalar_count", "json.is_whitespace"]:
        proof = claim(key)
        described = request(client, "get_contract", {"id": proof["obligation"]})["items"][0]
        assert described["contract"]["ensures"] == proof["statement"]["contract"]["ensures"]
    query = {
        "input": {"view": "string"},
        "output": "i64",
        "effects": ["memory.read"],
        "properties": ["nonnegative"],
        "ensures": ["eq", ["result"], ["length", ["arg", 0]]],
    }
    selected = request(client, "select_implementation", query)["selected"]
    assert selected["key"] == "string.scalar_count", selected
    # Counting scalar values excludes heap allocation from the body. The
    # worker must still import the view, so a zero allocation cap is unknown.
    bounded = request(client, "find", dict(query, constraints={"allocations": 0}))
    assert bounded["total"] == 0


def resource_choices(client):
    fp = {
        "capability": "math.variance",
        "requires": ["gt", ["length", ["arg", 0]], 0],
        "constraints": {"width_bits": 64, "precision_bits": 53, "rounding": "nearest_ties_even"},
    }
    facts = request(client, "select_implementation", fp)["selected"]["machine"]["arithmetic"]
    assert "f64" in facts["formats"] and facts["absolute_error_bound"] == "unknown"
    assert not request(client, "find", dict(fp, constraints={"precision_bits": 64}))["total"]
    assert not request(client, "find", dict(fp, constraints={"maximum_error": 0}))["total"]
    query = {
        "input": "u16",
        "output": "i64",
        "properties": ["big_endian_u16"],
        "memory_bytes": 64,
        "evidence": ["formal_proof", "memory_analysis"],
        "effects": ["memory.read", "memory.write", "heap.allocate", "output.write"],
        "objectives": ["minimize_auxiliary_memory"],
    }
    eligible = request(client, "select_implementation", query)
    assert eligible["selected"]["strategy"] == "direct" and eligible["total"] == 2
    ready = {m["strategy"]: m for m in eligible["items"]}
    first, second = ready["direct"], ready["buffered"]
    assert (
        first["capability"] == second["capability"]
        and first["specification"] != second["specification"]
    )
    exact = request(client, "find", dict(query, constraints={"maximum_auxiliary_memory": 49}))
    assert exact["total"] == 1 and exact["items"][0]["id"] == first["id"]
    target = dict(query, id=second["id"])
    short = request(client, "check_compatibility", dict(target, memory_bytes=49))["items"][0]
    assert short["status"] == "conditional" and "additional_precondition" in reasons(short)
    report = request(client, "estimate_resources", target)["items"][0]
    bound = report["resources"]["auxiliary_memory"]
    assert bound["basis"] == "proven" and bound["upper"] == 50 and bound["scope"] == "fresh_arena"
    assert report["observations"]["allocations"]["max"] == 1
    assert report["resources"]["allocations"] == {
        "basis": "static_analysis",
        "scope": "invocation",
        "upper": 1,
    }
    assert report["resource_evidence"]["model"] == "graphc.bounds/1"
    repeated = request(client, "check_compatibility", dict(target, constraints={"allocations": 1}))[
        "items"
    ][0]
    assert repeated["status"] == "compatible"
    # The wrapper expands the closed body in its own arena. The standalone
    # peak does not become an assumption at the call site.
    wrapped = request(client, "specialize", target)
    assert wrapped["status"] == "compatible", wrapped
    assert wrapped["evidence"][0]["details"]["expanded_obligations"] == [bound["obligation"]]
    assert wrapped["resolution"]["manifest"]["bounds"] == wrapped["resource_evidence"]
    outputs = [
        client.call("execute", id=m["subject"], args=[4660], memory_bytes=64)
        for m in (first, second)
    ]
    assert outputs[0]["output"]["digest"] == outputs[1]["output"]["digest"]
    actual = outputs[1]["memory"]["peak_bytes"]
    assert actual == bound["upper"]
    # Interleave warm batches and compare all output digests. Wall times
    # include MCP, process startup, linking and transport. No speed ordering
    # is assumed or fed back into a proof or a hard resource limit.
    cases = [[i * 257] for i in range(256)]
    timing = {"direct": [], "buffered": []}
    for trial in range(5):
        batches = []
        for item in (first, second) if trial % 2 == 0 else (second, first):
            start = time.monotonic_ns()
            measured = client.call("execute", id=item["subject"], inputs=cases, memory_bytes=64)
            timing[item["strategy"]].append(time.monotonic_ns() - start)
            assert measured["stats"]["compilation_executions"] == 0
            assert measured["results"] == [2] * len(cases)
            batches.append([row["digest"] for row in measured["outputs"]])
        assert batches[0] == batches[1]
    median = {method: sorted(values)[2] for method, values in timing.items()}
    return {
        "selected": first["strategy"],
        "other": second["strategy"],
        "arena_bytes_saved": actual - first["checks"]["memory_analysis"]["upper"],
        "warm_mcp_batch": {
            "environment": [platform.system(), platform.machine()],
            "trials": 5,
            "cases": len(cases),
            "median_ns": median,
            "observed_ns_saved": median["buffered"] - median["direct"],
        },
    }


def stream_program(client):
    """Keep provenance through the worker's separate streaming entry point."""
    plan = request(client, "specialize", {"capability": "io.copy_stream"})
    assert plan["status"] == "compatible"
    assert plan["compatibility_scope"] == "structural"
    assert {obligation["code"] for obligation in plan["obligations"]} == {
        "end_to_end_behavior_unproved",
        "shared_arena_budget",
        "aggregate_output_capacity",
    }
    tx = client.call("begin")["tx"]
    client.call("batch", tx=tx, changes=plan["changes"])
    replay = request(client, "specialize", {"resolution": plan["resolution"]}, tx=tx)
    assert replay["compatibility_scope"] == "structural"
    assert replay["obligations"] == plan["obligations"]
    data = "ABCDE"
    result = client.call(
        "execute",
        tx=tx,
        id=plan["entry"],
        args=[{"hex": ""}],
        input=data,
        stream={"chunk_bytes": 2},
    )
    assert result["stream"] == {"chunks": 3, "drains": 1}
    assert result["resolutions"][0]["id"] == plan["resolution"]["id"]
    assert client.call("output", digest=result["output"]["digest"])["data"] == data
    client.call("abort", tx=tx)
    return plan


def file_program(client, path):
    """B. Require a file operation, no names or intermediate types. Replay in verification."""
    call = client.call
    assert request(client, "find", READ)["total"] == 0
    tx = call("begin")["tx"]
    unconstrained = dict(READ)
    del unconstrained["requires"]
    suggestion = request(client, "compose", unconstrained, tx=tx)
    assert suggestion["status"] == "conditional" and len(suggestion["steps"]) == 4, suggestion
    needed = next(
        o["requires"] for o in suggestion["obligations"] if o["code"] == "additional_precondition"
    )
    assert needed == suggestion["resolution"]["manifest"]["request"]["requires"]
    assert suggestion["domain"] == {"requires": needed}
    assert not request(client, "compose", dict(READ, requires=True), tx=tx)["changes"]
    impossible = ["eq", ["arg", 1], 8193]
    assert not request(client, "compose", dict(READ, requires=impossible), tx=tx)["changes"]
    plan = request(client, "compose", dict(READ, memory_bytes=2048), tx=tx)
    assert plan["status"] == "compatible", plan
    assert 0 < plan["search"]["attempted"] <= 16 and plan["search"]["edges"] <= 8192
    assert [s["key"] for s in plan["steps"]] == [
        "io.read_at",
        "encoding.utf8_decode",
        "json.parse_document",
        "json.validate_user",
    ]
    assert [link["transfer"] for link in plan["connections"]] == ["borrow", "move", "borrow"]
    read = plan["steps"][0]
    assert read["compatibility_scope"] == "structural" and "contract" not in read["checks"]
    assert read["checks"]["domain"]["reason"] == "domain_coverage"
    proof_policy = dict(READ, output="bytes", evidence=["formal_proof"])
    assert not request(client, "select_implementation", proof_policy)["selected"]
    assert {ob["code"] for ob in plan["obligations"]} == {
        "provider_assumptions",
        "end_to_end_behavior_unproved",
        "shared_arena_budget",
    }
    # The only new code is call wiring. The plan leaves the transaction untouched.
    assert [op["args"]["kind"] for op in plan["changes"]] == ["function", "environment"]
    assert not call("search", tx=tx, text=plan["entry"])["total"]
    approved = call("preview", tx=tx, changes=plan["changes"])
    call("batch", tx=tx, changes=plan["changes"], if_review=approved["review"])
    pin = {key: plan["resolution"][key] for key in ("id", "revision")}
    pinned = request(client, "specialize", {"resolution": pin}, tx=tx)
    assert (
        pinned["domain"] == plan["domain"] == {"requires": READ["requires"], "memory_bytes": 2048}
    )
    assert pinned["obligations"] == plan["obligations"]
    args = {"id": plan["entry"], "tx": tx, "args": [0, 256]}
    valid = {"name": "🍊🍊🍊🍊🍊🍊", "id": -702}
    path.write_text(json.dumps(valid, ensure_ascii=False))
    result = call("execute", **args, live=True)
    assert result["result"] == valid
    assert result["external"]["mode"] == "live" and result["external"]["calls"] == 2
    boundary = request(client, "get_assumptions", {"id": plan["steps"][0]["id"]})["items"][0]
    assert boundary["permissions"]["io.read_at"]["granted"]
    assert boundary["applicability"]["external"]["abi"] == "graphc.provider/1"
    assert "command" not in str(boundary)
    assert result["memory"]["allocations"] > 0
    assert (
        call("execute", **args, replay=result["replay"], memory_bytes=2047, error=True)["error"]
        == "stale_resolution"
    )
    # The replay must not contact the selected file. Publication rechecks this test.
    path.write_text('{"id":7,"name":"Ada"}')
    assert call("execute", **args, live=True)["result"] == {"id": 7, "name": "Ada"}
    check = call("execute", **args, replay=result["replay"])
    assert check["result"] == valid and check["external"]["mode"] == "replay"
    replay_tx = call("begin")["tx"]
    offline = request(client, "compose", dict(READ, external="replay"), tx=replay_tx)
    call("batch", tx=replay_tx, changes=offline["changes"])
    invocation = dict(args, id=offline["entry"], tx=replay_tx)
    assert call("execute", **invocation, live=True, error=True)["error"] == "capability_denied"
    assert call("execute", **invocation, replay=result["replay"])["result"] == valid
    call("abort", tx=replay_tx)
    call(
        "add_test",
        tx=tx,
        subject=args["id"],
        args=args["args"],
        expected=valid,
        replay=result["replay"],
    )
    for data in [
        b"\xff",
        b'{"id":1',
        b'{"id":0,"id":2}',
        b'{"name":"user"}',
        b'{"name":"A","id":"7"}',
        b'{"id":1,"name":"A","extra":3}',
        b'{"id":1.0,"name":0}',
    ]:
        path.write_bytes(data)
        bad = call("execute", **args, live=True, error=True)
        assert bad["error"] in {"assertion", "unicode"}, bad
        assert "result" not in bad and "replay" not in bad
    # A caller cannot smuggle unchecked token spans into the schema stage.
    validator = plan["steps"][-1]["subject"]
    rejected = call(
        "execute",
        tx=tx,
        id=validator,
        args=[{"source": '{"id":7,"name":"Ada"}', "tokens": []}],
        error=True,
    )
    assert rejected["error"] == "assertion"
    checked = call("verify", id=plan["entry"], tx=tx)
    assert checked["ok"] and checked["stats"]["external_calls"] == 0
    assert checked["stats"]["external_replayed"] == 2
    assert request(client, "compose", dict(READ, depth=3), tx=tx)["status"] != "compatible"
    assert request(client, "compose", dict(READ, effects=[]), tx=tx)["changes"] == []
    assert call("commit", tx=tx)["ok"]
    return plan, result


def numeric_programs(client):
    """D and G. Reify one contract on two CPUs and pin the native choice."""
    call = client.call
    seen = []
    for arch in ("arm64", "x86_64"):
        tx = call("begin")["tx"]
        plan = request(
            client,
            "specialize",
            dict(SUM, target=arch, evidence=["formal_proof", "target_validation"]),
            tx=tx,
        )
        assert plan["status"] == "compatible" and plan["evidence"][0]["status"] == "proven"
        selected = plan["steps"][0]
        assert selected["strategy"] == arch
        seen.append(selected)
        call("batch", tx=tx, changes=plan["changes"])
        target = plan["resolution"]["manifest"]["target"]
        inputs = {"tx": tx, "id": plan["entry"], "triple": target["triple"]}
        first = call("compile", **inputs)
        objects = selected["checks"]["target_validation"]
        assert objects["scope"] == "object_emission" and objects["triple"] == target["triple"]
        unit = next(row for row in first["items"] if row["id"] == selected["subject"])
        assert objects["objects"] == [{"id": unit["id"], "digest": unit["object"]}]
        assert request(client, "specialize", {"resolution": plan["resolution"]}, tx=tx)["replayed"]
        warm = call("compile", **inputs, verbose=True)
        assert first["items"] == warm["items"] and warm["total"] == 2
        assert warm["stats"]["compilation_executions"] == 0
        assert warm["resolutions"][0]["steps"][0]["specification"] == selected["specification"]
        for emit in ("mlir", "llvm_ir"):
            unit = call("compile", **inputs, emit=emit)
            assert unit["ir"] and unit["resolutions"] == warm["resolutions"]
        wrong = "aarch64-unknown-linux-gnu" if arch == "x86_64" else "x86_64-pc-linux-gnu"
        assert (
            call("compile", **dict(inputs, triple=wrong), error=True)["error"] == "stale_resolution"
        )
        call("abort", tx=tx)
    assert seen[0]["id"] != seen[1]["id"]
    assert seen[0]["capability"] == seen[1]["capability"]
    assert seen[0]["specification"] == seen[1]["specification"]

    args = [[2147483647, 0, 1, 0]]
    test = {"args": args, "expected": -2147483648}
    plan = request(client, "specialize", dict(SUM, test=test))
    assert {e["status"] for e in plan["evidence"]} == {"proven", "passed"}
    tx = call("begin")["tx"]
    call("batch", tx=tx, changes=plan["changes"])
    assert call("commit", tx=tx)["ok"]
    built = call("compile", id=plan["entry"], verbose=True)
    assert call("execute", id=plan["entry"], args=args)["result"] == test["expected"]
    return plan, built


def replay_build(client, plan, first, *, fresh=False):
    """A pinned build must not choose a new implementation, even after library growth."""
    ref = plan["resolution"]
    replay = request(client, "specialize", {"resolution": ref})
    assert replay["replayed"] and replay["entry"] == plan["entry"] and replay["changes"] == []
    assert replay["resolution"] == ref
    bad = dict(ref, revision="0" * 64)
    assert (
        client.call("stdlib.specialize", request={"resolution": bad}, error=True)["error"]
        == "stale_resolution"
    )
    built = client.call("compile", id=plan["entry"], verbose=True)
    assert built["items"] == first["items"] and built["resolutions"] == first["resolutions"]
    checked = client.call("verify", id=plan["entry"], verbose=True)
    assert checked["ok"]
    stats = built["stats"]
    if fresh:
        assert stats["compilation_executions"] == len(built["items"]) and stats["query_reused"] == 0
        assert checked["stats"]["solver_checks"] and checked["stats"]["test_executions"]
    else:
        assert stats["compilation_executions"] == checked["stats"]["test_executions"] == 0
        assert checked["stats"]["solver_checks"] == 0
    return stats["queries"]["compile"], checked["stats"]["queries"]


def exported_resolution(cli, database, root, plan):
    """Keep replayable manifest bytes and semantic provenance with lowered objects."""
    outputs = []
    for mode in ("warm", "fresh", "archive"):
        directory = root / mode
        flag = "--library" if mode == "archive" else "--out"
        result = command(
            cli,
            "build",
            database,
            "--root",
            plan["entry"],
            flag,
            directory,
            *(["--no-cache"] if mode == "fresh" else []),
        )
        outputs.append(result["artifact"])
        header, *units = map(json.loads, (directory / "manifest.jsonl").read_text().splitlines())
        assert header["format"] == 3 and header["resolutions"] == result["resolutions"]
        pins = (directory / header["resolution_file"]).read_text().splitlines()
        assert len(pins) == 1 and json.loads(pins[0]) == plan["resolution"]
        selected = header["resolutions"][0]["steps"][0]
        assert selected["capability"] == plan["steps"][0]["capability"]
        assert selected["subject"] in {unit["id"] for unit in units}
        assert len(selected["specification_revision"]) == 64
        assert result["stats"]["compilation_executions"] == (len(units) if mode == "fresh" else 0)
    assert len(set(outputs)) == 1
    for emitted in (root / "warm").iterdir():
        assert emitted.read_bytes() == (root / "fresh" / emitted.name).read_bytes()


def retain_challenge(client):
    """Make a newly discovered failure searchable without modifying its package."""
    entry = request(client, "describe", {"capability": "math.min"})["items"][0]
    assert entry["challenges"] == 0
    identify = {"id": entry["id"]}
    law = dict(identify, ensures=["eq", OUT, ARG], retain=True)
    candidate = request(client, "get_counterexamples", law)["items"][0]
    disproved = candidate["challenges"][0]
    assert disproved["status"] == "disproven" and disproved["stats"]["solver_checks"] > 0
    witness = disproved["details"]["counterexample"]
    actual = client.call("execute", id=entry["subject"], args=witness["args"])
    assert actual["result"] == witness["actual"] != witness["args"][0]
    assert request(client, "get_counterexamples", identify)["items"][0]["challenges"] == []
    assert (
        request(client, "get_counterexamples", dict(law, ensures=True))["items"][0]["changes"] == []
    )
    tx = client.call("begin")["tx"]
    staged = client.call("batch", tx=tx, changes=candidate["changes"])
    record = disproved["proposed_record"]
    assert staged["changes"] == [dict(record, kind="environment")]
    assert not request(client, "get_counterexamples", law, tx=tx)["items"][0]["changes"]
    assert client.call("commit", tx=tx)["ok"]
    return record, disproved["key"], witness


def recall_challenge(client, original, *, reusable):
    record, key, witness = original
    entry = request(client, "describe", {"capability": "math.min"})["items"][0]
    assert entry["challenges"] == 1
    # No proposed predicate is supplied after restarting the agent.
    result = request(client, "get_counterexamples", {"id": entry["id"]})["items"][0]
    (remembered,) = result["challenges"]
    assert remembered["record"] == record and remembered["status"] == "disproven"
    assert remembered["key"] == key and remembered["details"]["counterexample"] == witness
    assert not result["changes"]
    if reusable:
        by_id = request(client, "get_counterexamples", {"id": record["id"]})["items"][0]
        assert by_id["challenges"][0]["key"] == key
        assert not request(client, "find", {"id": record["id"]})["total"]
    assert (remembered["stats"]["solver_checks"] == 0) == reusable
    return int(remembered["stats"]["solver_checks"] == 0)


def negative(client, *, reused):
    """F. Proposed totality of signed division fails. The failure survives a restart."""
    hit = request(client, "search", {"text": "quotient division"})["items"][0]
    contract = request(client, "get_contract", {"id": hit["id"]})["items"][0]["contract"]
    base = {"id": hit["id"], "ensures": contract["ensures"]}
    conditional = request(client, "check_compatibility", base)["items"][0]
    assert conditional["status"] == "conditional" and "additional_precondition" in reasons(
        conditional
    )
    exact = request(client, "check_compatibility", dict(base, requires=contract["requires"]))[
        "items"
    ][0]
    assert exact["status"] == "compatible"
    safe = ["eq", ["arg", 1], 2]
    stronger = request(client, "check_compatibility", dict(base, requires=safe))["items"][0]
    assert stronger["status"] == "compatible"
    impossible = request(client, "check_compatibility", dict(base, requires=["eq", ["arg", 1], 0]))[
        "items"
    ][0]
    assert impossible["status"] == "incompatible" and "disjoint_preconditions" in reasons(
        impossible
    )
    unknown = request(client, "check_compatibility", dict(base, requires=False))["items"][0]
    assert unknown["status"] == "unknown"
    # A conditional domain must not hide an unsatisfied evidence demand.
    both = [contract["capability"]] * 2
    extra = request(client, "compare_implementations", {"ids": both, "evidence": ["fuzzing"]})
    for direction in ("replacement", "reverse"):
        assert extra[direction]["status"] == "unknown"
        assert "missing_evidence" in reasons(extra[direction])
    checked = request(client, "compare_implementations", {"ids": both, "evidence": ["unit"]})
    assert checked["relation"] == "equivalent"
    assert checked["replacement"]["checks"]["consumer"]["unit"][0]["status"] == "passed"
    counter = request(client, "get_counterexamples", {"id": hit["id"]})["items"][0]["challenges"][0]
    assert counter["status"] == "disproven"
    assert counter["details"]["counterexample"]["args"] == [0, 0]
    assert (counter["stats"]["solver_checks"] == 0) == reused
    decisions = [row["status"] for row in (exact, stronger, conditional, impossible, unknown)]
    return {
        "key": counter["key"],
        "artifact": counter["evidence"],
        "decisions": decisions,
        "avoided": int(counter["stats"]["solver_checks"] == 0),
    }


def claim(key, pre, post, assumptions=()):
    return create(
        key + "/contract",
        "contract",
        {
            "subject": uid(key),
            "contract": {
                "requires": pre,
                "ensures": post,
                "assumptions": [uid(a + "/contract") for a in assumptions],
            },
        },
    )


def unit(key, x, expected):
    return create(key + "/test", "test", {"subject": uid(key), "args": [x], "expected": expected})


ARG, OUT = ["arg", 0], ["result"]


def package_reuse(mcp, db, sources):
    """C. A caller depends on the public theorem, with no algorithm pin."""
    manifest = {
        "format": "graphc.package/1",
        "name": "demo.client",
        "version": "1.0.0",
        "dependencies": {"std.encoding": "2.0.0"},
    }
    key = "ascii"

    def observe(client, **view):
        proof = client.call("verify", id=uid(key), verbose=True, **view)
        code = client.call("compile", id=uid(key), **view)
        assert proof["ok"]
        keys = {row["kind"]: row["key"] for row in proof["results"]}
        return keys, {item["id"]: item["object"] for item in code["items"]}

    with Client(mcp, db, *FLAGS, "--packages", sources, "--policy", "tested") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("package_install", manifest=manifest, tx=tx, preview=False)
        info = request(client, "describe", {"capability": "encoding.hex_value"}, tx=tx)["items"][0]
        ref = {"id": info["id"]}
        law = request(client, "get_contract", ref, tx=tx)["items"][0]["contract"]
        records = request(client, "get_evidence", ref, tx=tx)["items"][0]["records"]
        premise = next(row["obligation"] for row in records if row["method"] == "formal_proof")
        proof = claim(key, law["requires"], law["ensures"])
        proof["args"]["payload"]["contract"]["assumptions"] = [premise]
        changes = [function(key, ["call", info["subject"], ARG]), proof, unit(key, 97, 10)]
        call("batch", tx=tx, changes=changes)
        previous = call("commit", tx=tx)["committed"]
        old_keys, old_objects = observe(client)
        tx = call("begin")["tx"]
        # Isolate the hex_value implementation change from later added exports.
        manifest["dependencies"]["std.encoding"] = "2.1.0"
        update = call("package_update", tx=tx, manifest=manifest, preview=False)
        assert update["changes"] == [{"name": "std.encoding", "from": "2.0.0", "to": "2.1.0"}]
        stats = update["verification"]["stats"]
        assert stats["compilation_executions"] == 1 and stats["test_executions"] > 0
        keys, objects = observe(client, tx=tx)
        assert old_keys["contract"] == keys["contract"] and old_keys["test"] != keys["test"]
        assert old_objects[uid(key)] == objects[uid(key)]
        history = request(
            client, "compare_implementations", {"ids": [info["id"]] * 2, "from": previous}, tx=tx
        )
        assert history["relation"] == "equivalent" and history["implementation_evidence_changed"]
        assert history["before"]["specification"] == history["after"]["specification"]
        assert uid(key) in history["affected_consumers"]
        assert uid(key + "/contract") in history["reusable_evidence"]
        assert {premise, uid(key + "/test")} <= set(history["invalidated_evidence"])
        assert call("commit", tx=tx)["ok"] and observe(client) == (keys, objects)
    with Client(mcp, db, *FLAGS, "--no-cache") as fresh:
        assert observe(fresh) == (keys, objects)
    return {
        "consumer_proof_reused": old_keys["contract"] == keys["contract"],
        "consumer_object_reused": old_objects[uid(key)] == objects[uid(key)],
        "compilations": stats["compilation_executions"],
        "executed_tests": stats["test_executions"],
    }


def local_setup(client):
    """Pattern discovery suggests an abstraction. Registration requires evidence and authority."""
    call = client.call
    tx = call("begin")["tx"]
    changes = []
    for key, amount in [("increment", 1), ("increase", 3)]:
        body = ["add", ARG, amount]
        changes += [
            function(key, body),
            claim(key, True, ["eq", OUT, body]),
            unit(key, 41, 41 + amount),
        ]
    changes += [
        function("consumer", ["add", ["call", uid("increment"), ARG], 1]),
        claim("consumer", True, ["eq", OUT, ["add", ARG, 2]], ["increment"]),
        unit("consumer", 40, 42),
    ]
    call("batch", tx=tx, changes=changes)
    unmet = request(
        client,
        "find_missing_capabilities",
        {"input": "i64", "output": "i64", "properties": ["specialized_increment"]},
        tx=tx,
    )
    assert unmet["missing_direct_match"] and unmet["items"]
    pattern = next(item for item in unmet["items"] if uid("increment") in item["subjects"])
    assert uid("increase") in pattern["subjects"] and pattern["generalize"][0]["type"] == "i64"
    description = {
        "key": "examples.increment",
        "description": "Advance a signed word by one with wraparound.",
    }
    spec = {"subject": uid("increment"), "description": description}
    bad_tags = dict(description, properties=["positive"])
    unproved = request(client, "propose", dict(spec, description=bad_tags), tx=tx)
    assert (
        not unproved["accepted"]
        and unproved["obligations"][0]["code"] == "declared_properties_not_established"
    )
    plan = request(client, "propose", spec, tx=tx)
    if not plan["authorized"]:
        raise AssertionError("This test launches MCP with specification authority.")
    assert plan["accepted"] and plan["proof"]["status"] == "proven", plan
    assert len(plan["changes"]) == 5
    call("batch", tx=tx, changes=plan["changes"])
    first = plan["implementation"]["id"]
    weaker = request(client, "propose", dict(spec, subject=uid("increase"), replace=first), tx=tx)
    assert (
        not weaker["accepted"] and weaker["obligations"][0]["code"] == "protected_binding_conflict"
    )
    # A different variant may have a separate specification. Replacing
    # a consumer must still imply the original contract.
    changed = dict(description, variant="new")
    weaker = request(
        client,
        "propose",
        dict(spec, subject=uid("increase"), replace=first, description=changed),
        tx=tx,
    )
    assert not weaker["accepted"] and weaker["obligations"][0]["code"] == "weakened_contract", (
        weaker
    )
    call(
        "batch",
        tx=tx,
        changes=[
            function("alternative", ["sub", ARG, -1]),
            unit("alternative", 41, 42),
            claim("alternative", True, ["eq", OUT, ["add", ARG, 1]]),
        ],
    )
    replacement = request(
        client,
        "propose",
        dict(
            spec,
            subject=uid("alternative"),
            replace=first,
            description=dict(description, strategy="subtract"),
        ),
        tx=tx,
    )
    assert replacement["accepted"] and replacement["comparison"]["relation"] == "equivalent", (
        replacement
    )
    assert len(replacement["changes"]) == 3
    call("batch", tx=tx, changes=replacement["changes"])
    assert call("commit", tx=tx)["ok"]
    return first, plan["implementation"]["specification"]


def reuse(client, first):
    """C. Reestablish the same contract with different code. The caller proof survives."""
    call = client.call
    spec = {
        "id": first,
        "requires": True,
        "ensures": ["eq", OUT, ["add", ARG, 1]],
        "evidence": ["unit"],
    }
    assert request(client, "find", spec)["total"] == 1
    tx = call("begin")["tx"]
    locked = request(client, "specialize", spec, tx=tx)
    assert locked["status"] == "compatible", locked
    call("batch", tx=tx, changes=locked["changes"])
    call("compile", tx=tx, id=locked["entry"])
    call("mutate", tx=tx, id=uid("increment"), body=["sub", ARG, -1])
    assert call("compile", tx=tx, id=locked["entry"], error=True)["error"] == "stale_resolution"
    stale = call("verify", tx=tx, error=True)
    assert not stale["ok"] and stale["diagnostics"][0]["error"] == "stale_resolution", stale
    assert not call("commit", tx=tx, error=True)["ok"]
    call("abort", tx=tx)
    original = call("compile", id=uid("consumer"))
    before = call("verify", id=uid("consumer"), verbose=True)
    tx = call("begin")["tx"]
    call("mutate", tx=tx, id=uid("increment"), body=["sub", ARG, -1])
    report = call("verify", tx=tx, verbose=True)
    assert report["ok"], report["diagnostics"]
    queries = report["stats"]["queries"]
    assert queries["verify_contract"]["nodes"] == [uid("increment/contract")], queries[
        "verify_contract"
    ]
    assert set(queries["run_test"]["nodes"]) == {uid("increment/test"), uid("consumer/test")}, (
        queries["run_test"]
    )
    assert queries["compile"]["nodes"] == [uid("increment")], queries["compile"]
    current = call("compile", id=uid("consumer"), tx=tx)
    old_objects = {row["id"]: row["object"] for row in original["items"]}
    for item in current["items"]:
        if item["id"] == uid("consumer"):
            assert old_objects[item["id"]] == item["object"]
    # Optimizers may reduce both leaf expressions to identical object bytes.
    assert current["stats"]["compilation_executions"] == 0
    after = call("verify", id=uid("consumer"), tx=tx, verbose=True)

    def keys(result):
        return {r["kind"]: r["key"] for r in result["results"]}

    old, new = keys(before), keys(after)
    assert old["contract"] == new["contract"] and old["test"] != new["test"], (old, new)
    history = request(
        client,
        "compare_implementations",
        {"ids": [first, first], "from": call("history", limit=1)["head"]},
        tx=tx,
    )
    assert history["relation"] == "equivalent" and history["implementation_evidence_changed"]
    assert history["before"]["specification"] == history["after"]["specification"]
    assert uid("consumer/contract") in history["reusable_evidence"], history
    assert uid("consumer/test") in history["invalidated_evidence"]
    assert uid("consumer") in history["affected_consumers"]
    assert request(client, "find", spec, tx=tx)["total"] == 1
    assert call("commit", tx=tx)["ok"]
    return current, after


def guard_authority(mcp, database, spec):
    with Client(mcp, database, "--structured-only") as restricted:
        tx = restricted.call("begin")["tx"]
        node = restricted.call("query", tx=tx, id=spec, fields=["payload"])
        change = dict(node["payload"], ensures=True)
        assert (
            restricted.call("mutate", tx=tx, id=spec, payload=change, error=True)["error"]
            == "protected"
        )
        assert (
            restricted.call("query", tx=tx, id=spec, fields=["payload"])["payload"]
            == node["payload"]
        )
        restricted.call("abort", tx=tx)
        missing = request(
            restricted, "check_compatibility", dict(READ, capability="io.read_at", output="bytes")
        )
        assert "missing_launcher_grant" in reasons(missing["items"][0])


def proof_pipeline(client):
    """Propagate a stronger postcondition through a nontrivial call precondition."""
    call = client.call
    tx = call("begin")["tx"]
    items = [
        ("encode", "bool", "i64", ["if", ARG, 7, 11], True, ["gt", OUT, 5], False, 11),
        ("check", "i64", "bool", ["gt", ARG, 0], ["gt", ARG, 0], ["eq", OUT, True], 7, True),
    ]
    for key, param, result, body, pre, post, x, y in items:
        payload = {"interface": {"params": [param], "result": result}, "effects": [], "body": body}
        call(
            "batch",
            tx=tx,
            changes=[create(key, "function", payload), claim(key, pre, post), unit(key, x, y)],
        )
        proposal = request(
            client,
            "propose",
            {
                "subject": uid(key),
                "description": {
                    "key": "examples." + key,
                    "description": "Composition example " + key,
                },
            },
            tx=tx,
        )
        assert proposal["accepted"], proposal
        call("batch", tx=tx, changes=proposal["changes"])
    pipeline = {
        "input": "bool",
        "via": ["i64"],
        "output": "bool",
        "effects": [],
        "ensures": ["eq", OUT, True],
        "test": {"args": [True], "expected": True},
    }
    # Proof evidence for every stage plus a proven call domain does not
    # specify what the whole program should return.
    safety = {
        "input": "bool",
        "output": "bool",
        "steps": [
            {"capability": "examples.encode", "args": [["arg", 0]]},
            {"capability": "examples.check", "args": [["step", 0]]},
        ],
        "evidence": ["formal_proof"],
        "test": pipeline["test"],
    }
    safe = request(client, "compose", safety, tx=tx)
    assert safe["status"] == "compatible" and safe["compatibility_scope"] == "safety", safe
    assert safe["evidence"][0]["status"] == "proven"
    assert safe["obligations"] == [{"code": "end_to_end_behavior_unproved"}]
    call("batch", tx=tx, changes=safe["changes"])
    replay = request(client, "specialize", {"resolution": safe["resolution"]}, tx=tx)
    assert replay["compatibility_scope"] == "safety"
    assert replay["obligations"] == safe["obligations"]
    plan = request(client, "compose", pipeline, tx=tx)
    assert plan["status"] == "compatible" and plan["strategy"] == "compose", plan
    assert plan["compatibility_scope"] == "checked_contract"
    assert {e["status"] for e in plan["evidence"]} == {"passed", "proven"}
    link = plan["connections"][0]
    assert link["reason"] == "contract_implication" and link["obligation"] == uid("encode/contract")
    assert len(plan["changes"]) == 4 and not plan["obligations"]
    call("batch", tx=tx, changes=plan["changes"])
    replay = request(client, "specialize", {"resolution": plan["resolution"]}, tx=tx)
    assert replay["compatibility_scope"] == "checked_contract"
    assert not replay["obligations"]
    assert call("execute", tx=tx, id=plan["entry"], inputs=[[False], [True]])["results"] == [
        True,
        True,
    ]
    bad = request(client, "compose", dict(pipeline, ensures=["eq", OUT, False]), tx=tx)
    assert bad["status"] != "compatible" and bad["changes"] == [], bad
    call("abort", tx=tx)
    return plan


def rate(hits, total):
    return round(100 * hits / total, 2) if total else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    cli, mcp = args.bin / "graphc", args.bin / "graph-mcp"
    with tempfile.TemporaryDirectory() as temp:
        start = time.monotonic()
        root = Path(temp)
        database = root / "app.sqlite"
        obligations, upgrade = install(cli, database, root)
        data, grants = root / "input.json", root / "grants.json"
        data.write_text("{}")
        grants.write_text(
            json.dumps(command(sys.executable, EXAMPLES / "stdlib" / "provider.py", "--legacy", "--read", data))
        )
        with Client(mcp, database, *FLAGS, "--capabilities", grants) as client:
            scores = discovery(client)
            published_guarantees(client)
            resources = resource_choices(client)
            streamed = stream_program(client)
            counter = negative(client, reused=False)
            learned = retain_challenge(client)
            t0 = time.monotonic()
            file_plan, observed = file_program(client, data)
            seconds = time.monotonic() - t0
            numeric, built = numeric_programs(client)
            exported_resolution(cli, database, root, numeric)
            formal = proof_pipeline(client)
            first, spec = local_setup(client)
            guard_authority(mcp, database, spec)
            current, checked = reuse(client, first)

        with Client(mcp, database, *FLAGS) as restarted:
            retained = negative(restarted, reused=True)
            assert retained == dict(counter, avoided=1)
            recalled = recall_challenge(restarted, learned, reusable=True)
            compiled, verified = replay_build(restarted, numeric, built)
            assert (
                restarted.call(
                    "execute", id=file_plan["entry"], args=[0, 256], replay=observed["replay"]
                )["result"]
                == observed["result"]
            )
        with Client(mcp, database, *FLAGS, "--no-cache") as fresh:
            replay_build(fresh, numeric, built, fresh=True)
            assert counter == negative(fresh, reused=False)
            assert recall_challenge(fresh, learned, reusable=False) == 0
            assert fresh.call("compile", id=uid("consumer"))["items"] == current["items"]
            again = fresh.call("verify", id=uid("consumer"), verbose=True)
            assert [(r["key"], r["status"]) for r in again["results"]] == [
                (r["key"], r["status"]) for r in checked["results"]
            ]
            assert discovery_fresh(fresh) == ["exchange", "insertion"]
        with Client(mcp, database, *FLAGS, "--policy", "tested") as changed:
            assert (
                changed.call("compile", id=numeric["entry"], error=True)["error"]
                == "stale_resolution"
            )
            blocked = changed.call("verify", id=numeric["entry"], error=True)
            assert blocked["diagnostics"][0]["error"] == "stale_resolution"
        with Client(mcp, database, "--tools", "stdlib.find,stdlib.describe") as minimal:
            assert {tool["name"] for tool in minimal.rpc("tools/list", {})["tools"]} == {
                "stdlib.find",
                "stdlib.describe",
            }
            assert request(minimal, "find", SORT)["total"] == 2
        proofs = [verified[name] for name in ("run_test", "verify_contract")]
        plans = [file_plan, formal, numeric, streamed]
        decisions = counter["decisions"]
        # Counts describe these deterministic examples only, never unseen requests.
        print(
            json.dumps(
                {
                    "installed_obligations": obligations,
                    "package_upgrade": upgrade,
                    "matrix": scores,
                    "resolved_without_synthesis_pct": rate(scores["resolved"], scores["matrix"]),
                    "contract_decisions": decisions,
                    "contract_compatibility_resolution_pct": rate(
                        sum(state != "unknown" for state in decisions), len(decisions)
                    ),
                    "decision_accuracy_pct": rate(scores["correct"], scores["matrix"]),
                    "incorrect_acceptances": scores["false_positives"],
                    "incorrect_acceptance_pct": rate(scores["false_positives"], scores["rejected"]),
                    "resource_comparison": resources,
                    "programs": len(plans),
                    "multi_stage_programs_pct": rate(
                        sum(len(p["steps"]) > 1 for p in plans), len(plans)
                    ),
                    "warm_compilation_hit_pct": rate(
                        compiled["reused"], compiled["reused"] + compiled["executed"]
                    ),
                    "warm_evidence_reuse_pct": rate(
                        sum(q["reused"] for q in proofs),
                        sum(q["reused"] + q["executed"] for q in proofs),
                    ),
                    "llm_tokens_per_resolved_obligation": 0,
                    "synthesized_implementation_nodes": sum(
                        edit["args"]["kind"] == "operation" for p in plans for edit in p["changes"]
                    ),
                    "counterexamples_reused": retained["avoided"] + recalled,
                    "file_program_observation": observed["memory"],
                    "file_program_exercise_seconds": round(seconds, 3),
                    "demo_seconds": round(time.monotonic() - start, 3),
                },
                sort_keys=True,
            )
        )


def discovery_fresh(client):
    result = request(client, "find", SORT)
    assert result["stats"]["query_reused"] == 0 and result["stats"]["solver_checks"] > 0
    published_guarantees(client)
    return sorted(item["strategy"] for item in result["items"])


if __name__ == "__main__":
    main()
