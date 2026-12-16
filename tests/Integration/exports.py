"""Protect the public interface across drafts, fresh stores and artifact consumers."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, server, examples, cc, cxx = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client, function


def graph(*args, payload=None, error=None):
    cmd = subprocess.run(
        [cli, *args],
        check=False,
        input=json.dumps(payload) if payload else "",
        text=True,
        capture_output=True,
        timeout=60,
    )
    assert cmd.returncode == (1 if error else 0), cmd
    result = json.loads(cmd.stderr if error else cmd.stdout)
    if error:
        assert result["error"] == error, result
    return result


release = json.loads((Path(examples) / "release.json").read_text())
inc, twice, unit, integration, first, second = [c["args"]["id"] for c in release["changes"]]
module = "20000000-0000-4000-8000-000000000007"


def create(payload):
    return {"op": "graph.create", "args": {"kind": "module", "id": module, "payload": payload}}


def mutate(uuid, **args):
    return {"op": "graph.mutate", "args": {"id": uuid, **args}}


def declaration(names, entry=None):
    interface = {"exports": names}
    if entry is not None:
        interface["entry"] = entry
    return {"format": "graphc.exports/1", "interface": interface}


def export(fn, claim, pins):
    return {
        "target": fn,
        "interface": {"params": ["i64"], "result": "i64"},
        "effects": [],
        "contracts": {claim: pins[claim]},
    }


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "release.sqlite"
    seed = graph("apply", db, "--policy", "release", payload=release)
    baseline = graph("build", db)["artifact"]
    pins = {row["id"]: row["revision"] for row in seed["changes"]}
    labels = {"inc": export(inc, first, pins), "twice": export(twice, second, pins)}
    payload = declaration(labels, "twice")
    assert json.loads((Path(examples) / "release-api.json").read_text()) == {
        "changes": [create(payload)]
    }
    graph("apply", db, payload={"changes": [create(payload)]}, error="protected")
    graph("run", db, "--expect-interface", "0" * 64, "--", "40", error="interface_mismatch")
    with Client(server, db, "--allow-spec-changes", "--policy", "release") as client:
        call = client.call
        assert call("exports")["selection"] == "legacy"
        assert call("execute", entry="twice", args=[40], error=True)["error"] == "missing_entry"
        call("branch", name="before")
        tx = call("begin")["tx"]
        bad = call("create", tx=tx, kind="module", payload=payload, dependencies=[], error=True)
        assert bad["error"] == "field"
        assert (
            call(
                "create",
                tx=tx,
                kind="module",
                payload=declaration({"a__b": labels["inc"]}),
                error=True,
            )["error"]
            == "module"
        )
        staged = call("batch", tx=tx, changes=[create(payload)])
        assert staged["staging_stats"]["verification_executions"] == 1
        assert call("exports")["total"] == 0
        assert call("dependents", tx=tx, id=second)["items"][0]["id"] == module
        edges = call("dependencies", tx=tx, id=module)["items"]
        assert {(d["id"], d["via"]) for d in edges} == {
            (inc, "abi"),
            (twice, "abi"),
            (first, "contract"),
            (second, "contract"),
        }
        # Collisions are rejected even when the previous module check was green.
        for other in [
            declaration({"twice": labels["inc"]}),
            declaration({"add": labels["inc"]}, "add"),
        ]:
            assert (
                call("create", tx=tx, kind="module", payload=other, error=True)["error"]
                == "ambiguous_entry"
            )
        assert (
            call("mutate", tx=tx, id=inc, payload=dict(function(1), effects=["input"]), error=True)[
                "error"
            ]
            == "export_abi"
        )
        assert (
            call(
                "mutate",
                tx=tx,
                id=inc,
                payload=dict(function(1), interface={"params": [], "result": "i64"}),
                error=True,
            )["error"]
            == "export_abi"
        )
        changed = {
            "subject": inc,
            "contract": {"requires": True, "ensures": True, "assumptions": []},
        }
        failure = call("mutate", tx=tx, id=first, payload=changed, error=True)
        assert failure["error"] == "export_contract" and failure["node"] == first, failure
        assert call("exports", tx=tx)["snapshot"] == staged["snapshot"]
        published = call("commit", tx=tx)
        assert published["stats"]["query_executions"] == 0

    with Client(server, db, "--structured-only", "--policy", "release") as client:
        call = client.call
        listing = call("exports", limit=1, verbose=True)
        assert listing["selection"] == "protected" and listing["total"] == 2
        digest = listing["public_interface"]
        assert listing["stats"]["queries"]["check_module"]["reused"] == 1
        assert listing["items"][0]["contracts"] == labels["inc"]["contracts"]
        tail = call("exports", offset=listing["next"], module=module)["items"]
        assert tail == [
            {
                "id": twice,
                "module": module,
                "name": "twice",
                "default": True,
                "c_function": "graphc_export_twice",
            }
        ]
        assert call("exports", name="twice")["items"] == tail
        assert call("exports", name="missing")["total"] == 0
        info = call("explain", id=module)
        assert info["query"] == "check_module" and info["cache_status"] == "current"
        assert {r.get("facet") for r in info["items"] if r["id"] == inc} == {None, "effects", "abi"}
        assert call("execute", id=inc, entry="inc", args=[0], error=True)["error"] == "field"
        assert (
            call("compile", entry="twice", expect_interface="0" * 64, error=True)["error"]
            == "interface_mismatch"
        )
        assert call("compile", entry="inc", emit="mlir")["id"] == inc
        assert call("compile", entry="twice")["total"] == 2
        # The older branch cannot silently acquire new public bindings via merge.
        other = call("begin", branch="before")["tx"]
        assert call("merge", tx=other, source="main", error=True)["error"] == "protected"
        assert call("exports", tx=other)["total"] == 0
        call("abort", tx=other)
        tx = call("begin")["tx"]
        assert call("remove", tx=tx, id=module, error=True)["error"] == "protected"
        assert call("mutate", tx=tx, id=module, payload={}, error=True)["error"] == "protected"
        call("batch", tx=tx, changes=[mutate(twice, name="private"), mutate(inc, name="twice")])
        assert (
            call("execute", tx=tx, entry="twice", args=[40], expect_interface=digest)["result"]
            == 42
        )
        assert (
            call("execute", tx=tx, entry="private", args=[40], error=True)["error"]
            == "missing_entry"
        )
        renamed = call("commit", tx=tx)
        assert renamed["snapshot"] == published["snapshot"]
        assert renamed["stats"]["query_executions"] == 0
        tx = call("begin")["tx"]
        # The export table never substitutes for validating its pinned guarantee.
        call("mutate", tx=tx, id=inc, body=["add", ["arg", 0], 2])
        assert call("exports", tx=tx)["public_interface"] == digest
        assert not call("commit", tx=tx, error=True)["ok"]
        call("mutate", tx=tx, id=inc, body=["sub", ["arg", 0], -1])
        checked = call("verify", tx=tx, verbose=True)
        assert checked["stats"]["queries"]["check_module"]["reused"] == 1
        assert checked["stats"]["queries"]["verify_contract"]["nodes"] == [first]
        assert checked["stats"]["queries"]["compile"]["nodes"] == [inc]
        assert checked["stats"]["test_executions"] == 2
        call("abort", tx=tx)

    assert graph("run", db, "--", "40")["result"] == 42
    assert graph("run", db, "--entry", "twice", "--", "40")["result"] == 42
    graph("run", db, "--entry", "private", error="missing_entry")
    graph(
        "build",
        db,
        "--expect-interface",
        "0" * 64,
        "--exe",
        root / "blocked",
        error="interface_mismatch",
    )
    assert not (root / "blocked").exists()
    assert graph("run", db, "--root", inc, "--", "41")["result"] == 42
    exe = root / "program"
    linked = graph("build", db, "--exe", exe, "--expect-interface", digest, "--policy", "release")
    assert linked["entry"] == twice and linked["public_interface"] == digest
    assert linked["artifact"] == baseline and linked["stats"]["query_executions"] == 0
    assert native(exe, 40) == "42"
    fresh = graph("build", db, "--no-cache", "--expect-interface", digest, "--policy", "release")
    assert fresh["artifact"] == baseline and fresh["stats"]["verification_executions"] > 0
    out = root / "host"
    graph("build", db, "--out", out)
    header, *units = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    assert header["public_interface"] == digest
    assert units[1]["exports"][0]["default"]
    guards = root / "guards.o"
    subprocess.run([cc, "-std=c11", "-c", out / header["guards"], "-o", guards], check=True)
    for compiler, std, extension in [(cc, "c11", "c"), (cxx, "c++20", "cpp")]:
        adapter = out / f"adapter.{extension}"
        adapter.write_text(
            '#include "graphc.h"\nint main(void) { return graphc_export_twice(40) != graphc_export_inc(41); }\n'
        )
        host = root / f"consumer-{extension}"
        subprocess.run(
            [
                compiler,
                "-std=" + std,
                "-Wall",
                "-Wextra",
                "-Werror",
                adapter,
                guards,
                *(out / u["file"] for u in units),
                "-o",
                host,
            ],
            check=True,
        )
        assert native(host) == ""
    selected = root / "inc"
    graph("build", db, "--entry", "inc", "--out", selected)
    assert "graphc_export_twice" not in (selected / "graphc.h").read_text()

    archive, consumer, key, cache = (
        root / "program.gcs",
        root / "copy.sqlite",
        root / "worker",
        root / "cache",
    )
    pin = graph("snapshot", "export", db, archive)["archive"]
    worker = graph("cache", "keygen", key)["worker"]
    evidence = graph("cache", "export", db, cache, "--sign", key, "--policy", "release")
    graph("cache", "import", consumer, cache, evidence["manifest"], "--trust", worker)
    command = ["snapshot", "import", consumer, archive, "--expect", pin, "--policy", "release"]
    graph(*command, error="protected")
    loaded = graph(*command, "--allow-spec-changes", "--verbose")
    assert loaded["stats"]["query_executions"] == 0
    assert loaded["stats"]["queries"]["check_module"]["reused"] == 1
    assert graph("run", consumer, "--expect-interface", digest, "--", "40")["result"] == 42

    with Client(server, db, "--allow-spec-changes") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=module, payload=declaration(labels, "inc"))
        changed = call("diff", tx=tx)["items"][0]
        assert changed["possible_weakening"] and {"entry", "exports"} <= set(changed["changes"])
        assert changed["previous_entry"] == "twice" and changed["entry"] == "inc"
        assert changed["bindings_changed"] == 0
        # A rebind under the same name must report the changed guarantee too.
        call(
            "mutate",
            tx=tx,
            id=module,
            payload=declaration({"inc": labels["twice"], "twice": labels["twice"]}, "inc"),
        )
        changed = call("diff", tx=tx)["items"][0]
        assert changed["bindings"] == [
            {"name": "inc", "previous_target": inc, "target": twice, "contracts_changed": True}
        ]
        call("mutate", tx=tx, id=module, payload=declaration(labels, "inc"))
        call("commit", tx=tx)
    graph("run", db, "--expect-interface", digest, "--", "40", error="interface_mismatch")
    assert graph("run", db, "--", "40")["result"] == 41
    assert graph("run", db, "--snapshot", str(renamed["committed"]), "--", "40")["result"] == 42
    updated = graph("build", db)
    assert updated["public_interface"] != digest and updated["artifact"] == baseline
    assert updated["stats"]["query_executions"] == 0
