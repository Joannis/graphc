"""Independently verify and corrupt proof DAGs for real contracts and closures."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import tempfile

from flow import create
from service import Client, run
from specializations import a, b, stage
from variants import label

out = ["result"]


def claim(name, subject, ensures, requires=True, assumes=()):
    return label(name, "contract", {"subject": "$" + subject, "contract": {
        "requires": requires, "ensures": ensures, "assumptions": ["$" + x for x in assumes]}})


def main(tools, root):
    db = root / "proofs.sqlite"
    alone = root / "independent"
    alone.mkdir()
    mcp, cli, checker = (tools / k for k in ("graph-mcp", "graphc", "graph-proof"))
    flags = ["--allow-spec-changes"]
    word = {"ref": "$Word"}
    both = ["and", a, b]
    disjunction = ["not", ["or", ["not", a], ["not", b]]]
    tiny = lambda n: ["literal", "i8", n]
    two = {"array": "bool", "length": 2}
    either = {"ok": "bool", "error": "i8"}
    option = {"variant": {"nothing": {}, "some": {"value": "bool"}, "third": {}}}
    choose = ["if", ["is_case", a, "some"], ["case_field", a, "some", "value"], False]
    value = ["if", ["is_ok", a], ["unwrap", a], False]
    changes = [
        label("Word", "type", {"format": "graphc.type/1", "layout": "i8"}),
        label("One", "constant", {"format": "graphc.constant/2", "resources": {"type": word, "value": 1}}),
        create("andFn", ["bool", "bool"], "bool", both, effects=[]),
        claim("demorgan", "andFn", ["eq", out, disjunction]),
        create("plus", ["i64", "i64"], "i64", ["add", a, b], effects=[]),
        claim("commute", "plus", ["eq", out, ["add", b, a]]),
        create("toggle", ["bool"], "bool", ["not", a], effects=[]),
        claim("opposite", "toggle", ["ne", out, a]),
        create("double", ["bool"], "bool", ["call", "$toggle", ["call", "$toggle", a]], effects=[]),
        claim("inverse", "double", ["eq", out, a], assumes=["opposite"]),
        create("next", [word], word, ["add", ["const", "$One"], a], effects=[]),
        claim("successor", "next", ["eq", ["sub", out, tiny(1)], a]),
        create("shift", ["i8"], "i8", ["shl", a, tiny(1)], effects=[]),
        claim("twice", "shift", ["eq", out, ["mul", a, tiny(2)]]),
        create("divide", ["i8"], "i8", ["div", a, a], effects=[]),
        claim("nonzero", "divide", ["eq", out, tiny(1)], ["ne", a, tiny(0)]),
        create("guard", ["bool"], "bool", ["assert", a, a], effects=[]),
        claim("restricted", "guard", out, a),
        create("pick", [two, "i64"], "bool", ["at", a, b], effects=[]),
        claim("range", "pick", ["eq", out, ["if", ["eq", b, 0], ["at", a, 0], ["at", a, 1]]],
              ["and", ["ge", b, 0], ["lt", b, 2]]),
        create("option", [option], "bool", choose, effects=[]),
        claim("exhaustive", "option", ["eq", out, choose]),
        create("side", [either], "bool", value, effects=[]),
        claim("left", "side", ["eq", out, value]),
        create("count", ["i8"], "i8", ["fold", 2, 2, a, ["add", ["local", 0], tiny(1)]], effects=[]),
        claim("loop", "count", ["eq", out, ["add", a, tiny(2)]]),
        create("decimal", ["f64"], "f64", a, effects=[]),
        claim("float", "decimal", ["eq", out, a]),
        create("expensive", ["i64", "i64"], "i64", ["mul", a, b], effects=[]),
        claim("nonlinear", "expensive", ["eq", out, ["mul", a, b]]),
        claim("universal", "andFn", ["or", ["ne", ["proof_index"], 5], ["eq", out, both]]),
    ]
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="certificates")
        ids = stage(call, changes)
        root_id = ids["demorgan"]

        def cert(key="demorgan", **options):
            return call("certificate", id=ids[key], verbose=True, **options)

        pin = cert(request={"mode": "pin"})
        assert pin["status"] == "pinned" and pin["stats"]["solver_checks"] == 0
        assert call("verify", id=root_id)["ok"]
        proof = cert()
        assert proof["status"] == "proven" and proof["format"] == guide["format"], proof
        assert proof["theorem"] == pin["theorem"] and proof["rules"] > 0
        assert proof["stats"]["queries"]["verify_contract"]["reused"]
        assert proof["stats"]["solver_checks"] == 0
        assert call("explain", id=root_id, query="certificate")["cache_status"] == "current"
        warm = cert()
        assert warm["artifact"] == proof["artifact"] and not warm["stats"]["query_executions"]
        exported = cert(request={"mode": "export"})
        doc = exported["certificate"]
        rules = doc["proofs"][root_id]
        assert rules["nodes"] and rules["rules"]
        def check(value, **extra):
            return call("check_certificate", id=root_id, request={"certificate": value}, **extra)
        checked = check(doc)
        assert checked["digest"] == proof["digest"] and not checked["stats"]["solver_checks"]
        assert check(doc)["stats"]["query_executions"] == 0
        assert check({"status": "proven"})["status"] == "rejected"
        for name in ("successor", "inverse", "nonzero", "twice", "restricted",
                     "range", "exhaustive", "left", "loop", "universal"):
            report = cert(name, request={"mode": "export"})
            assert report["status"] == "proven", (name, {k: v for k,v in report.items() if k != "stats"})
            if name == "inverse":
                assert report["claims"] == 2
                missing = report["certificate"]
                del missing["proofs"][ids["opposite"]]
                bad = call("check_certificate", id=ids[name], request={"certificate": missing})
                assert bad["status"] == "rejected"
            if name == "successor":
                closure = report["certificate"]["theorem"]
                assert ids["One"] in closure["constants"] and ids["Word"] in closure["layouts"]
        failed = cert("float", request={"mode": "export"})
        assert failed["status"] == "unsupported" and "certificate" not in failed
        unknown = cert("nonlinear")
        assert unknown["status"] == "unknown" and not unknown["reusable"]
        large = cert("commute", request={"mode": "export"})
        assert large["status"] == "proven" and not large["inline_available"]
        assert "certificate" not in large

        for subject, pre, expected in (("guard", True, "disproven"), ("andFn", False, "unsupported")):
            tx = call("begin")["tx"]
            payload = {"subject": ids[subject], "contract": {"requires": pre, "ensures": True, "assumptions": []}}
            ref = call("create", tx=tx, kind="contract", payload=payload)["id"]
            failed = call("certificate", id=ref, tx=tx, request={"mode": "export"})
            assert failed["status"] == expected and "certificate" not in failed, failed
            call("abort", tx=tx)

        # A different valid implementation invalidates the implementation pin,
        # even when the proof of the same logical relation survives.
        tx = call("begin")["tx"]
        call("mutate", id=ids["andFn"], tx=tx, body=["and", b, a])
        replacement = cert(tx=tx)
        assert replacement["status"] == "proven" and replacement["statement"] == proof["statement"]
        assert replacement["theorem"] != pin["theorem"]
        assert check(doc, tx=tx)["reason"] == "theorem pin mismatch"
        call("abort", tx=tx)
        # Bind the original DAG to a *genuinely pinned* but false claim. Even
        # with a matching theorem digest, its derivation must fail.
        tx = call("begin")["tx"]
        wrong = ["not", both]
        call("mutate", id=ids["andFn"], tx=tx, body=wrong)
        forged = deepcopy(doc)
        forged["theorem"]["functions"][ids["andFn"]]["body"] = wrong
        bad_pin = cert(tx=tx, request={"mode": "pin"})["theorem"]
        rejection = check(forged, tx=tx)
        assert rejection["status"] == "rejected" and rejection["reason"] != "theorem pin mismatch", rejection
        call("abort", tx=tx)
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["toggle"], body=["not", ["not", ["not", a]]])
        revised = cert("inverse", tx=tx)
        assert revised["status"] == "proven" and revised["theorem"] != cert("inverse")["theorem"]
        call("abort", tx=tx)
        call("certificate", id=root_id, request={"mode": "approve"}, error=True)
        call("certificate", id=ids["andFn"], error=True)
        call("check_certificate", id=root_id, error=True)
        # None of these mutations touches the trusted theorem pin.
        broken = []
        for edit in (
            lambda p: p["nodes"][0].__setitem__(1, 200000),
            lambda p: p["nodes"][0].__setitem__(2, p["nodes"][0][1]),
            lambda p: p["rules"].pop(),
            lambda p: p["rules"][0].__setitem__(3, 0 if p["rules"][0][3] else 1),
            lambda p: p["rules"].append(p["rules"][0]),
            lambda p: p["rules"].clear(),
            lambda p: p.__setitem__("claimed_status", "proven"),
        ):
            bad = deepcopy(doc)
            edit(bad["proofs"][root_id])
            assert check(bad)["status"] == "rejected"
            broken.append(bad)

    def verify_text(text, expected, success=False):
        result = subprocess.run([checker, "-", "--expect", expected], cwd=alone, input=text,
                                text=True, capture_output=True, timeout=30)
        if success:
            assert result.returncode == 0 and not result.stderr, result
            return json.loads(result.stdout)
        assert result.returncode == 1 and not result.stdout and json.loads(result.stderr)["error"], result

    # Process isolation. Only a separate local JSON document and independently
    # supplied theorem digest travel to the standalone checker.
    for name, summary in (("demorgan", proof), ("commute", large)):
        path = alone / (name + ".json")
        issued = run(root, cli, "certificate", db, ids[name], path)
        assert issued["digest"] == summary["digest"] and not issued["stats"]["solver_checks"]
        assert path.stat().st_size == issued["bytes"]
        detached = run(alone, checker, path.name, "--expect", summary["theorem"])
        assert detached["status"] == "proven" and detached["digest"] == summary["digest"]
        run(root, cli, "certificate", db, ids[name], path, error="file")
        if name == "demorgan":
            assert json.loads(path.read_text()) == doc
        else:
            assert issued["bytes"] > 1024 * 1024
        path.unlink()
    assert not list(alone.iterdir())
    valid = json.dumps(doc)
    assert verify_text(valid, pin["theorem"], True)["digest"] == proof["digest"]
    verify_text(valid, "0"*64)
    verify_text(json.dumps(forged), bad_pin)
    for value in broken:
        verify_text(json.dumps(value), pin["theorem"])
    for malformed in (valid[:-1], valid + "[]", '{"format":"extra",' + valid[1:], "[]", "false",
                      "["*1000 + "]"*1000, '{"theorem":-18446744073709551616}'):
        verify_text(malformed, pin["theorem"])
    with Client(mcp, db, *flags, "--no-cache") as client:
        detached = client.call("check_certificate", id=root_id, request={"certificate": doc})
        assert detached["digest"] == proof["digest"] and not detached["stats"]["solver_checks"]
        fresh = client.call("certificate", id=root_id)
        assert fresh["artifact"] == proof["artifact"] and not fresh["stats"]["query_reused"]
        assert fresh["stats"]["solver_checks"] > 0
        fresh_wide = client.call("certificate", id=ids["commute"], request={"mode": "export"})
        assert fresh_wide["artifact"] == large["artifact"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
