"""Build, lock and exercise typed native packages in separate executables."""

import argparse
import contextlib
import copy
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from service import EXAMPLES, Client, connect, drain, run, service

sys.path.insert(0, str(EXAMPLES))
from native_sqlite import build as kv


def save(path, value):
    path.write_text(json.dumps(value))
    return path


def program(executable, *args, error=None):
    child = subprocess.run(
        [executable, *args],
        cwd=executable.parent,
        env={"PATH": "/usr/bin:/bin"},
        stdin=subprocess.DEVNULL,
        text=True,
        capture_output=True,
        timeout=15,
        check=False,
    )
    if error:
        assert child.returncode != 0 and not child.stdout, child
        assert json.loads(child.stderr)["error"] == error, child
    else:
        assert child.returncode == 0 and not child.stderr, child
        return json.loads(child.stdout)


def published(root, tools, cc):
    cli = tools / "graphc"
    linked = kv.build(cli, cc, root)
    app = root / "app.sqlite"
    config = json.loads((root / "links.json").read_text())
    binding = config["bindings"]["kv"]
    receipt = linked["native"]
    assert receipt["format"] == "graphc.resource-resolution/1"
    assert receipt["protocols"] == {}
    assert receipt == json.loads((root / "resolution.json").read_text())
    assert receipt["max_calls"] == 256
    assert receipt["bindings"]["kv"]["contract"] == kv.MANIFEST["native"]
    assert binding["sha256"] == receipt["bindings"]["kv"]["sha256"]
    assert str(root) not in json.dumps(receipt)
    assert linked["stats"]["external_calls"] == 0
    assert receipt["bindings"]["kv"]["package_version"] == "2.0.0"
    with Client(tools / "graph-mcp", app, "--structured-only") as client:
        call = client.call
        desc = call("describe", topic="native")
        assert desc["abi"] == "graphc.native/1"
        assert desc["handle"] == kv.CAPS["sqlite.open"]["result"]
        assert desc["resource_links"] == config["format"]
        item = call("packages", name="example.sqlite")["items"][0]
        assert item["native"]["operations"] == 4 and "manifest" not in item
        full = call("packages", name="example.sqlite", verbose=True)["items"][0]
        assert full["manifest"] == kv.MANIFEST and "object" not in json.dumps(full)
        assert full["digest"] == binding["digest"]
        entry = kv.identity("main")
        assert (
            call("execute", id=entry, args=[42], live=True, error=True)["error"]
            == "capability_denied"
        )
        replay = kv.transcript(42)
        checked = call("execute", id=entry, args=[42], replay=replay)
        assert checked["result"] == {"ok": 42} and checked["stats"]["external_replayed"] == 4
        # A failed write skips the read. All returned branches close exactly once.
        for index, result, failure in (
            (1, {"error": "step"}, "step"),
            (2, {"error": "missing"}, "missing"),
            (2, {"error": "column_type"}, "column_type"),
            (3, False, "close"),
        ):
            failed = kv.transcript(42)
            rows = failed["calls"]
            rows[index]["result"] = result
            if index == 1:
                rows.pop(2)
            observed = call("execute", id=entry, args=[42], replay=failed)
            assert observed["result"] == {"error": failure}
            assert observed["stats"]["external_replayed"] == len(rows)
        replay["calls"][1]["args"][-1] = 100
        assert (
            call("execute", id=entry, args=[42], replay=replay, error=True)["error"]
            == "replay_mismatch"
        )

    build = [cli, "build", app, "--policy", "tested", "--native", root / "links.json"]
    for name, flags in [("warm", []), ("fresh", ["--no-cache"]), ("optimized", ["-O2"])]:
        exe = root / name
        report = run(root, *build, *flags, "--exe", exe)
        stats = report["stats"]
        assert stats["external_calls"] == 0 and report["link_executions"] == 1
        if name != "optimized":
            assert report["native"] == receipt and report["artifact"] == linked["artifact"]
            # Four wrapper cases and four complete or short-circuited round trips.
            assert stats["external_replayed"] == (19 if flags else 0)
            assert stats["test_executions"] == (8 if flags else 0)
        if name == "warm":
            assert stats["compilation_executions"] == 0
        for n in (0, 42, -(2**63), 2**63 - 1):
            assert program(exe, *kv.GRANTS, str(n)) == {"ok": n}
        for grants in [
            [],
            kv.GRANTS[2:],
            [*kv.GRANTS, *kv.GRANTS[:2]],
            [*kv.GRANTS, "--grant", "unknown"],
        ]:
            program(exe, *grants, "42", error="capability_denied")

    # Operator changes re-link the bridge. They cannot poison the worker cache.
    relocated = copy.deepcopy(config)
    adapter = root / "relocated.o"
    shutil.copyfile(binding["object"], adapter)
    relocated["bindings"]["kv"]["object"] = str(adapter)
    option = save(root / "relocated.json", relocated)
    same = run(root, cli, "build", app, "--native", option, "--exe", root / "same")
    assert same["native"] == receipt
    relocated["bindings"]["kv"]["grants"]["sqlite.put"] = 2
    save(option, relocated)
    changed = run(
        root,
        cli,
        "build",
        app,
        "--policy",
        "tested",
        "--native",
        option,
        "--exe",
        root / "different",
    )
    assert changed["artifact"] == linked["artifact"]
    assert changed["native"]["digest"] != receipt["digest"]
    assert changed["stats"]["compilation_executions"] == changed["stats"]["test_executions"] == 0
    adapter.write_bytes(adapter.read_bytes() + b"changed")
    for flags in ([], ["--no-cache"]):
        run(
            root,
            cli,
            "build",
            app,
            "--native",
            option,
            "--exe",
            root / "stale",
            *flags,
            error="native_digest",
        )
        assert not (root / "stale").exists()

    path = root / "denied"
    run(root, cli, "build", app, "--exe", path, error="capability")
    run(root, cli, "build", app, "--library", path, error="capability")
    run(root, cli, "build", app, "--native", option, error="usage")
    run(root, cli, "run", app, "--native", option, "--", "42", error="usage")
    run(root, cli, "run", app, "--", "42", error="capability_denied")
    assert not path.exists()
    # Keep both approvals. Some fixtures intentionally exercise legacy
    # link semantics, including graphs rejected by a resource link.
    save(root / "resource-links.json", config)
    config["format"] = "graphc.native-links/1"
    del config["protocols"], config["transport"], binding["library_dirs"]
    save(root / "links.json", config)
    legacy = run(root, *build, "--exe", root / "legacy")
    save(root / "legacy-resolution.json", legacy["native"])
    assert legacy["native"]["format"] == "graphc.native-resolution/1"
    assert legacy["artifact"] == linked["artifact"] and not legacy["stats"]["test_executions"]
    return app, config, full["exports"]


def sqlite_faults(root, cli, cc, app):
    """Run real SQLite failures and two injected cleanup failures in linked children."""
    original = (kv.HERE / "adapter.c").read_text()
    approved = json.loads((root / "resource-links.json").read_text())
    for name, old, new in (
        ("open", "CREATE TABLE kv", "CREATE TABLE"),
        ("prepare", "INTO kv VALUES", "INTO unknown_table VALUES"),
        ("bind", "stmt, 2, call->arguments[3]", "stmt, 3, call->arguments[3]"),
        ("step", "v INTEGER NOT NULL", "v INTEGER NOT NULL CHECK (v < 0)"),
        ("missing", "WHERE k = ?1", "WHERE k <> ?1"),
        ("column_type", "SELECT v FROM", "SELECT CAST(v AS TEXT) FROM"),
        ("finalize", "sqlite3_finalize(stmt)", "failed(sqlite3_finalize(stmt))"),
        ("close", "sqlite3_close(object)", "failed(sqlite3_close(object))"),
    ):
        assert old in original, name
        source = original.replace(old, new)
        if name in ("finalize", "close"):
            # Release the real object, then simulate an error from the native call.
            source = (
                "#include <sqlite3.h>\n"
                "static int failed(int rc) { return rc == SQLITE_OK ? SQLITE_IOERR : rc; }\n"
                + source
            )
        path = root / ("fault-" + name + ".c")
        path.write_text(source)
        links = copy.deepcopy(approved)
        links["bindings"]["kv"].update(kv.adapter(cc, path, path.with_suffix(".o")))
        selected = save(path.with_suffix(".json"), links)
        exe = path.with_suffix("")
        linked = run(root, cli, "build", app, "--native", selected, "--exe", exe)
        assert not linked["stats"]["test_executions"]
        if name == "open":
            program(exe, *kv.GRANTS, "42", error="capability_failed")
        else:
            assert program(exe, *kv.GRANTS, "42") == {"error": name}


def reject_links(root, cli, app, original):
    def reject(expected, *, remove=(), document=None, **changes):
        config = copy.deepcopy(original)
        if document:
            config.update(document)
        binding = config["bindings"]["kv"]
        for field in remove:
            del binding[field]
        binding.update(changes)
        option = save(root / "denied.json", config)
        path = root / "denied"
        run(root, cli, "build", app, "--native", option, "--exe", path, error=expected)
        assert not path.exists()

    reject("native_links", command="not a linker input")
    reject("native_links", libraries=["-Wl,anything"])
    reject("native_links", object="relative.o")
    reject("native_links", object=str(root))
    reject("native_links", document={"max_resources": 65})
    reject("target", document={"target": "other"})
    reject("capability_denied", document={"max_resources": 0})
    reject("capability_denied", digest="0" * 64)
    reject("capability_denied", package="uninstalled")
    reject("native_digest", sha256="0" * 64)
    grants = dict.fromkeys(kv.CAPS, 1)
    reject("native_links", grants={**grants, "sqlite.get": 0})
    reject("native_links", grants={**grants, "sqlite.get": 257})
    reject("capability_denied", grants={**grants, "extra": 1})
    split = copy.deepcopy(original["bindings"])
    split["other"] = {**split["kv"], "grants": {"sqlite.get": 1}}
    del split["kv"]["grants"]["sqlite.get"]
    reject("capability_denied", document={"bindings": split})
    del grants["sqlite.get"]
    reject("capability_denied", grants=grants)
    # A launcher-specified contract for local code cannot stand in for a
    # package digest, even when it copies the whole contract verbatim.
    reject("capability_denied", remove=("package", "digest"), contract=kv.MANIFEST["native"])

    def reject_package(change):
        manifest = copy.deepcopy(kv.MANIFEST)
        change(manifest["native"])
        option = save(root / "bad-package.json", manifest)
        run(
            root,
            cli,
            "package",
            "pack",
            root / "package.sqlite",
            "--manifest",
            option,
            "--store",
            root / "denied",
            error="native_contract",
        )
        assert not (root / "denied").exists()

    reject_package(lambda v: v.update(object="/operator/location"))
    reject_package(lambda v: v["operations"].pop("sqlite.put"))
    reject_package(lambda v: v["operations"]["sqlite.put"]["interface"].update(result="u8"))
    reject_package(lambda v: v["operations"].update(extra=v["operations"]["sqlite.open"]))
    reject_package(lambda v: v["operations"]["sqlite.put"].pop("wrapper"))
    reject_package(lambda v: v["operations"]["sqlite.get"]["wrapper"].update(inline=False))
    reject_package(lambda v: v["operations"]["sqlite.close"]["wrapper"].update(outcome="handle"))
    reject_package(lambda v: v["operations"]["sqlite.open"]["wrapper"]["calls"].append("strcmp"))


def semantic_native(root, tools, config):
    """Find, compose, pin and link a dataflow plan without operation names."""
    app = root / "plan.sqlite"
    cli = tools / "graphc"
    policy = ["--policy", "tested"]
    spec = ["--allow-spec-changes", *policy]
    run(
        root,
        cli,
        "package",
        "install",
        app,
        "--packages",
        root / "sources.json",
        "--locked",
        root / "graphc.lock",
        *spec,
    )
    providers = save(
        root / "providers.json",
        {
            "format": "graphc.capabilities/1",
            "grants": {
                name: {
                    "interface": sig,
                    "command": ["/usr/bin/false"],
                    "max_calls": 1,
                    "timeout_ms": 1000,
                }
                for name, sig in kv.CAPS.items()
            },
        },
    )
    run(
        root,
        cli,
        "run",
        root / "app.sqlite",
        "--capabilities",
        providers,
        "--",
        "42",
        error="capability_denied",
    )
    handle = kv.CAPS["sqlite.open"]["result"]
    result = kv.CAPS["sqlite.get"]["result"]
    key = ["literal", "i64", 7]
    value = ["arg", 0]
    ref = ["step", 0]
    selector = {"external": "native", "trust_external": True, "evidence": ["unit"]}
    opened = {"params": [], "output": handle, "args": []}
    put = {
        "params": [handle, "i64", "i64"],
        "output": kv.CAPS["sqlite.put"]["result"],
        "args": [ref, key, value],
    }
    get = {"params": [handle, "i64"], "output": result, "args": [ref, key]}
    close = {"params": [handle], "output": "bool", "args": [ref]}
    request = {**selector, "params": ["i64"], "output": result, "steps": [opened, put, get]}
    # Exercise historical links with an open and a returned write Result.
    # Only the checked schedule below may read after a successful write.
    replay = copy.deepcopy(kv.transcript(42))
    replay["calls"] = replay["calls"][:2]
    selected = copy.deepcopy(config)
    for name in ("sqlite.get", "sqlite.close"):
        del replay["capabilities"][name]
        del selected["bindings"]["kv"]["grants"][name]
    option = save(root / "plan-links.json", selected)
    with Client(
        tools / "graph-mcp", app, *spec, "--structured-only", "--capabilities", providers
    ) as client:
        call = client.call
        schemas = {s["name"]: s["inputSchema"] for s in client.rpc("tools/list", {})["tools"]}
        assert "native" in schemas["stdlib.find"]["properties"]["external"]["enum"]
        wiring = schemas["stdlib.compose"]["properties"]["request"]["properties"]
        assert wiring["result_step"]["maximum"] == 7
        find = {**selector, "params": []}
        found = call("stdlib.find", request=find)
        assert found["total"] == 1
        item = found["items"][0]
        assert item["key"] == "sqlite.open" and item["package"] == "example.sqlite"
        assert "heap.allocate" in item["effects"] and "process.spawn" not in item["effects"]
        boundary = item["checks"]["external"]
        assert boundary["operator_link_required"] and boundary["library"] == "sqlite3"
        assert boundary["ownership"]["sqlite.open"]["mode"] == "create"
        assert item["checks"]["unit"][0]["status"] == "passed"
        assert (
            call("execute", id=item["subject"], args=[], live=True, error=True)["error"]
            == "capability_denied"
        )
        for change in (
            {"effects": []},
            {"trust_external": False},
            {"external": "live"},
            {"evidence": ["formal_proof"]},
        ):
            rejected = call("stdlib.find", request={**find, **change})
            assert not rejected["items"] and rejected["excluded"]
        # Check the status so the invalid subsequent use reaches the ownership checker.
        after_close = get | {
            "when": ["step", 1],
            "otherwise": ["literal", result, {"error": "close"}],
        }
        for steps, output, reason in [
            ([opened, close, after_close], result, "handle_not_live"),
            (
                [opened, {**get, "args": [["literal", handle, kv.HANDLE], key]}],
                result,
                "expected_created_handle",
            ),
            ([opened], handle, "handle_expires_at_return"),
        ]:
            bad = call("stdlib.compose", request={**request, "steps": steps, "output": output})
            assert bad["status"] == "unknown" and not bad["changes"], bad
            failure = bad["obligations"][0]
            assert failure["code"] == "native_ownership" and failure["detail"]["reason"] == reason
        reopened = opened | {"when": ["step", 1], "otherwise": ref}
        for mode in ("native", "replay"):
            stale = request | {
                "steps": [opened, close, reopened],
                "result_step": 0,
                "output": handle,
                "external": mode,
            }
            bad = call("stdlib.compose", request=stale)
            assert bad["status"] == "unknown" and not bad["changes"], bad
            assert bad["obligations"][0]["detail"]["reason"] == "resource_lifetime"
        unclosed = request | {
            "steps": [opened, put, opened],
            "result_step": 1,
            "output": put["output"],
        }
        bad = call("stdlib.compose", request=unclosed)
        assert not bad["changes"]
        assert bad["obligations"][0]["detail"]["reason"] == "unreleased_resource"
        # A registered Result or fallible close can never be discarded by
        # switching to plain dataflow or to replay-only candidate discovery.
        for mode in ("native", "replay"):
            for unchecked in (request, request | {"steps": [opened, get, close], "result_step": 1}):
                bad = call("stdlib.compose", request=unchecked | {"external": mode})
                assert bad["status"] == "unknown" and not bad["changes"], bad
                issue = bad["obligations"][0]
                assert issue["code"] == "unverified_candidate"
                assert issue["detail"]["error"] == "unchecked_result"
        scoped = request | {
            "steps": [opened | {"defer": {**close, "error": "close"}}, put, get],
            "recovery": kv.recovery_policy(),
        }
        legacy = request | {"steps": [opened, put], "output": put["output"]}
        plans = {}
        for mode in ("native", "replay", "scoped"):
            closing = mode == "scoped"
            criteria = scoped if closing else legacy | {"external": mode}
            recording = kv.transcript(42) if closing else replay
            expected = {"ok": 42} if closing else {"ok": "stored"}
            plan = call("stdlib.compose", request=criteria)
            assert plan["status"] == "compatible", plan
            names = ["sqlite.open", "sqlite.put"]
            if closing:
                names.extend(["sqlite.get", "sqlite.close"])
                assert plan["result_step"] == 2 and plan["package_resources_checked"]
                report = plan["semantic_obligations"]
                assert report["package_resources_checked"] and report["peak_live"] == 1
                assert not any(o["code"] == "unused_external_result" for o in plan["obligations"])
            assert [step["key"] for step in plan["steps"]] == names
            assert all(len(s["evidence"]) == 1 for s in plan["resolution"]["manifest"]["steps"])
            obligations = [v["code"] for v in plan["obligations"]]
            assert obligations.count("native_assumptions") == len(names)
            links = 0 if mode == "replay" else len(names)
            assert obligations.count("operator_link_required") == links
            assert "end_to_end_behavior_unproved" in obligations
            tx = call("begin")["tx"]
            call("batch", tx=tx, changes=plan["changes"])
            call(
                "add_test",
                tx=tx,
                subject=plan["entry"],
                args=[42],
                expected=expected,
                replay=recording,
            )
            call("commit", tx=tx)
            pinned = call("stdlib.compose", request={"resolution": plan["resolution"]})
            assert pinned["replayed"] and not pinned["changes"]
            assert pinned["stats"]["test_executions"] == 0
            checked = call("execute", id=plan["entry"], args=[42], replay=recording)
            assert checked["result"] == expected
            assert checked["stats"]["external_replayed"] == len(names)
            plans[mode] = plan["entry"]
    build = [cli, "build", app, *policy, "--native", option, "--root"]
    denied = root / "replay-only"
    run(root, *build, plans["replay"], "--exe", denied, error="capability_denied")
    assert not denied.exists()
    resources = json.loads((root / "resource-links.json").read_text())
    protected = resources | {
        "format": "graphc.obligation-links/1",
        "entry": plans["scoped"],
        "policy": report["policy"],
        "obligations": scoped["recovery"],
    }
    checked_links = save(root / "checked-links.json", protected)
    for mode, links, grants, expected in (
        ("native", option, kv.GRANTS[:4], {"ok": "stored"}),
        ("scoped", checked_links, kv.GRANTS, {"ok": 113}),
    ):
        reports = []
        command = [cli, "build", app, *policy, "--native", links, "--root", plans[mode]]
        for flags in ([], ["--no-cache"]):
            exe = root / (mode + ("-fresh" if flags else "-warm"))
            report = run(root, *command, "--exe", exe, *flags)
            reports.append((report["native"], report["artifact"]))
            assert report["stats"]["external_calls"] == 0
            assert program(exe, *grants, "113") == expected
        assert reports[0] == reports[1]


def upgrades(root, cli, original, config):
    """Re-establish package authority after a snapshot round trip and an upgrade."""
    project = root / "replica"
    app = project / ".graphc" / "graph.sqlite"
    app.parent.mkdir(parents=True)
    archive = root / "app.gcs"
    grants = root / "links.json"
    policy = ["--policy", "tested"]
    spec = ["--allow-spec-changes", *policy]
    run(root, cli, "snapshot", "export", original, archive)
    run(root, cli, "snapshot", "import", app, archive, "--allow-spec-changes")
    command = [cli, "build", app, *policy, "--native"]
    before = run(root, *command, grants, "--exe", root / "restored")
    assert before["native"] == json.loads((root / "legacy-resolution.json").read_text())

    # A module projection excludes the installation receipt. Authority must
    # still be checked in the source snapshot, even with implicit DB selection.
    module = kv.identity("app.module")
    export = {
        "target": kv.identity("main"),
        "interface": {"params": ["i64"], "result": kv.RESULT},
        "effects": [],
        "capabilities": kv.CAPS,
    }
    interface = {"entry": "lookup", "exports": {"lookup": export}}
    payload = {"format": "graphc.exports/1", "interface": interface}
    change = {"op": "graph.create", "args": {"kind": "module", "id": module, "payload": payload}}
    kv.graph(cli, "apply", app, *spec, data={"changes": [change]})
    projected = [cli, "build", "--module", module, *policy, "--native"]
    linked = run(project, *projected, grants, "--exe", "lookup")
    assert linked["native"] == before["native"] and linked["module"] == module
    assert program(project / "lookup", *kv.GRANTS, "17") == {"ok": 17}
    local = copy.deepcopy(config)
    binding = local["bindings"]["kv"]
    del binding["package"], binding["digest"]
    binding["contract"] = kv.MANIFEST["native"]
    run(
        project,
        *projected,
        save(root / "bypass.json", local),
        "--exe",
        "bypass",
        error="capability_denied",
    )
    assert not (project / "bypass").exists()

    def package(manifest, db):
        source = root / manifest["version"]
        catalog = root / (manifest["version"] + ".json")
        doc = save(root / "new.json", manifest)
        release = run(
            root,
            cli,
            "package",
            "pack",
            db,
            "--manifest",
            doc,
            "--store",
            source,
            *policy,
        )["release"]
        run(root, cli, "package", "index", source, "--config", catalog)
        return [cli, "package", "update", app, "--packages", catalog, *spec], release["digest"]

    # Even an identical graph gets a new package pin with a new release.
    next_version = {**kv.MANIFEST, "version": "2.0.1"}
    update, pin = package(next_version, root / "package.sqlite")
    assert run(root, *update)["ok"]
    unapproved = root / "unapproved"
    run(root, *command, grants, "--exe", unapproved, error="capability_denied")
    assert not unapproved.exists()
    approved = copy.deepcopy(config)
    approved["bindings"]["kv"]["digest"] = pin
    refreshed = save(root / "new-links.json", approved)
    after = run(root, *command, refreshed, "--exe", root / "upgraded")
    assert before["artifact"] == after["artifact"]
    assert before["native"]["digest"] != after["native"]["digest"]
    assert after["stats"]["test_executions"] == after["stats"]["compilation_executions"] == 0
    assert program(root / "upgraded", *kv.GRANTS, "1234") == {"ok": 1234}

    # Changing the assumptions in both the manifest and the applicability
    # record preserves every function. It still needs independent review.
    changed = copy.deepcopy(kv.MANIFEST)
    changed["version"] = "2.1.0"
    changed["native"]["assumptions"].append("May write to a temporary file.")
    graph = kv.package_graph()
    graph["changes"][0]["args"]["payload"]["external"] = changed["native"]
    db = root / "changed.sqlite"
    kv.graph(cli, "apply", db, *spec, data=graph)
    update, _ = package(changed, db)
    status = run(root, cli, "package", "status", app)
    for flags in ([], ["--no-cache"]):
        run(root, *update, *flags, error="package_interface")
        assert run(root, cli, "package", "status", app) == status


def lifetimes(root, cli, app, config, exports):
    def call(op, *args):
        return ["call", exports[op], *args]

    handle = ["local", 0]
    get = call("get", handle, 7)
    stale = [
        "let",
        call("open"),
        ["assert", call("close", handle), ["let", call("open"), call("get", ["local", 1], 7)]],
    ]
    flipped = ["with", handle, "nonce", ["add", ["field", handle, "nonce"], ["literal", "u64", 1]]]
    first = ["local", 0]
    retry_missing = ["if", ["is_ok", first], first, call("get", ["local", 1], 7)]
    cases = {
        "stale": (stale, "native_resource"),
        "forged": (["let", call("open"), call("get", flipped, 7)], "native_resource"),
        "double": (["let", call("open"), ["let", call("open"), get]], "native_resource_limit"),
        "calls": (
            ["let", call("open"), ["let", get, retry_missing]],
            "capability_limit",
        ),
        "bypass": (
            ["let", call("open"), ["external", "sqlite.get", handle, 7]],
            "capability_denied",
        ),
        "missing": (["let", call("open"), get], None),
    }
    signature = {
        "interface": {"params": [], "result": kv.CAPS["sqlite.get"]["result"]},
        "effects": [],
        "capabilities": kv.CAPS,
    }
    changes = [kv.create(name, signature, body) for name, (body, _) in cases.items()]
    kv.graph(cli, "apply", app, "--allow-spec-changes", data={"changes": changes})
    configured = copy.deepcopy(config)
    configured["bindings"]["kv"]["grants"]["sqlite.open"] = 2
    policy = save(root / "two-opens.json", configured)
    for name, (_, error) in cases.items():
        exe = root / name
        args = [cli, "build", app, "--native", policy, "--exe", exe, "--root", kv.identity(name)]
        if name == "bypass":
            run(root, *args, error=error)
            assert not exe.exists()
        else:
            run(root, *args)
            answer = program(exe, *kv.GRANTS, error=error)
            if error is None:
                assert answer == {"error": "missing"}


def standalone(root, cli, cc, app):
    """Reuse an existing unmodified external graph and supply a launcher-owned contract."""
    db = root / "sensor.sqlite"
    kv.graph(
        cli,
        "apply",
        db,
        "--allow-spec-changes",
        data=json.loads((EXAMPLES / "sensor.json").read_text()),
    )
    target = kv.graph(cli, "version")["target"]
    probe = kv.adapter(cc, Path(__file__).with_name("native_probe.c"), root / "probe.o")
    abi = {"params": ["u32"], "result": "f64"}

    def operation(interface, ownership="value"):
        return {"interface": interface, "ownership": ownership, "effects": ["device.read"]}

    def links(operations, grant, version="1", targets=None, resources=0):
        contract = {
            "abi": "graphc.native/1",
            "library": "probe",
            "version": version,
            "targets": targets or [target],
            "assumptions": ["Trust the fixed test adapter."],
            "operations": operations,
        }
        binding = {**probe, "grants": grant, "contract": contract, "libraries": []}
        return save(
            root / "sensor-links.json",
            {
                "format": "graphc.native-links/1",
                "target": target,
                "max_resources": resources,
                "bindings": {"probe": binding},
            },
        )

    name = "sensors.temperature"
    op, grants = {name: operation(abi)}, {name: 1}
    flags = ["--grant", name]
    command = [cli, "build", db, "--policy", "tested", "--native"]
    exe = root / "sensor"
    run(root, *command, links(op, grants), "--exe", exe)
    assert program(exe, *flags, "42") == 68.0
    program(exe, *flags, "0", error="capability_failed")
    program(exe, *flags, "1", error="capability_response")

    # A required host path is never inferred from an operation grant.
    config = json.loads(links(op, grants).read_text())
    binding = config["bindings"]["probe"]
    binding["contract"]["options"] = ["calibration"]
    path = root / "configured.json"
    configured = root / "configured"
    run(root, *command, save(path, config), "--exe", configured, error="native_links")
    config.update(format="graphc.native-links/2", transport=None)
    binding["library_dirs"] = []
    report = run(root, *command, save(path, config), "--exe", configured)
    assert report["native"]["transport"] is None
    assert report["native"]["bindings"]["probe"]["contract"]["options"] == ["calibration"]
    option = ["--option", "calibration", root / "calibration"]
    program(configured, *flags, "42", error="capability_denied")
    program(configured, *option, "42", error="capability_denied")
    program(configured, *flags, *option, *option, "42", error="capability_denied")
    assert program(configured, *flags, *option, "42") == 68.0
    assert program(configured, *option, "42", *flags) == 68.0
    program(
        configured, *flags, "--option", "calibration", "relative", "42", error="capability_denied"
    )

    kinds = ["environment", "hostname", "address", "port"]
    named = [{"name": kind, "kind": kind} for kind in kinds]
    typed = root / "typed"
    for bad in (
        [{"name": "calibration", "kind": "environment"}],
        [{"name": "bad", "kind": "shell"}],
        [{"name": "bad", "kind": "port", "default": "80"}],
        [{"name": 'bad"', "kind": "address"}],
    ):
        binding["contract"]["options"] = ["calibration", *bad]
        run(root, *command, save(path, config), "--exe", typed, error="native_contract")
        assert not typed.exists()
    binding["contract"]["options"] = ["calibration", *named]
    report = run(root, *command, save(path, config), "--exe", typed)
    assert report["native"]["format"] == "graphc.native-resolution/3"
    assert report["native"]["bindings"]["probe"]["contract"]["options"] == ["calibration", *named]

    def selected(variable="APP_3", hostname="localhost", address="127.0.0.1", port="8080"):
        result = []
        for kind, value in zip(kinds, (variable, hostname, address, port), strict=True):
            result.extend(("--option", kind, value))
        return result

    assert program(typed, *flags, *option, *selected(), "42") == 68.0
    assert (
        program(typed, *flags, *option, *selected("_", "test.local.", "::1", "65535"), "42") == 68.0
    )
    for args in (
        [],
        selected("A=b"),
        selected("1VAR"),
        selected("a" * 256),
        selected(hostname="-invalid"),
        selected(hostname="a..b"),
        selected(hostname="x-" + ".test"),
        selected(hostname="x" * 64),
        selected(address="localhost"),
        selected(address="127.0.0.1:42"),
        selected(port="0"),
        selected(port="01"),
        selected(port="65536"),
        selected(port="80x"),
    ):
        program(typed, *flags, *option, *args, "42", error="capability_denied")
    program(
        typed,
        *flags,
        "--option",
        "calibration",
        "relative",
        *selected(),
        "42",
        error="capability_denied",
    )

    mismatch = root / "mismatch"
    run(root, *command, links(op, grants, "2"), "--exe", mismatch)
    program(mismatch, *flags, "42", error="native_abi")
    wrong = {"sensors.temperature": operation({"params": ["i32"], "result": "f64"})}
    run(root, *command, links(wrong, grants), "--exe", root / "wrong", error="capability_denied")
    known = kv.graph(cli, "version")["targets"]
    foreign = next(t for t in known if t != target and "-ios" not in t)
    for triple, code in [(foreign, "target"), ("arm64-apple-ios17.0.0", "native_contract")]:
        assert triple in known
        run(
            root,
            *command,
            links(op, grants, targets=[triple]),
            "--exe",
            root / "foreign",
            error=code,
        )

    # A local import can coexist with a locked package in one executable.
    # The grants are checked against the exact caller for each operation.
    mixed = copy.deepcopy(json.loads((root / "links.json").read_text()))
    mixed["bindings"].update(json.loads(links(op, grants).read_text())["bindings"])
    result = {"record": {"temperature": "f64", "value": "i64"}}
    both = kv.create(
        "both",
        {
            "interface": {"params": ["u32", "i64"], "result": result},
            "effects": [],
            "capabilities": {**kv.CAPS, name: abi},
        },
        [
            "record",
            {
                "temperature": ["external", name, ["arg", 0]],
                "value": checked_lookup(["arg", 1]),
            },
        ],
    )
    kv.graph(cli, "apply", app, "--allow-spec-changes", data={"changes": [both]})
    exe = root / "both"
    built = run(
        root,
        cli,
        "build",
        app,
        "--root",
        kv.identity("both"),
        "--native",
        save(root / "mixed.json", mixed),
        "--exe",
        exe,
    )
    assert set(built["native"]["bindings"]) == {"kv", "probe"}
    assert program(exe, *flags, *kv.GRANTS, "42", "73") == {"temperature": 20.0, "value": 73}
    program(exe, *kv.GRANTS, "42", "73", error="capability_denied")

    # A provider cannot alias two resource kinds even with identical graph layouts.
    handle = kv.CAPS["sqlite.open"]["result"]
    create = {"params": [], "result": handle}
    read = {"params": [handle], "result": "bool"}
    resources = {
        "probe.new": operation(create, {"mode": "create", "resource": "first"}),
        "probe.other": operation(create, {"mode": "create", "resource": "second"}),
        "probe.read": operation(read, {"mode": "borrow", "resource": "second"}),
    }
    cross = kv.create(
        "cross",
        {
            "interface": {"params": [], "result": "bool"},
            "effects": [],
            "capabilities": {"probe.new": create, "probe.read": read},
        },
        ["external", "probe.read", ["external", "probe.new"]],
    )
    value = {"record": {"code": "u8", "ready": "bool"}}
    transform = {"params": [value], "result": value}
    flip = kv.create(
        "flip",
        {"interface": transform, "effects": [], "capabilities": {"probe.flip": transform}},
        ["external", "probe.flip", ["arg", 0]],
    )
    writer = kv.create(
        "writer",
        {"interface": transform, "effects": ["output"], "capabilities": {"probe.flip": transform}},
        ["let", ["emit_text", "prefix"], ["external", "probe.flip", ["arg", 0]]],
    )
    # Each operation individually permits the request. The final call
    # must still fit within the activation-wide budget.
    unary = {"params": ["i64"], "result": "i64"}
    ticks = {"probe.tick": unary, "probe.total": unary}
    calls = kv.create(
        "ticks",
        {"interface": unary, "effects": [], "capabilities": ticks},
        [
            "external",
            "probe.total",
            ["fold", 256, ["arg", 0], 0, ["external", "probe.tick", ["add", ["local", 0], 1]]],
        ],
    )
    raw = root / "raw.sqlite"
    kv.graph(
        cli, "apply", raw, "--allow-spec-changes", data={"changes": [cross, flip, writer, calls]}
    )
    exe = root / "ticks"
    tick_policy = links({n: operation(sig) for n, sig in ticks.items()}, dict.fromkeys(ticks, 256))
    run(
        root,
        cli,
        "build",
        raw,
        "--root",
        kv.identity("ticks"),
        "--native",
        tick_policy,
        "--exe",
        exe,
    )
    permitted = ["--grant", "probe.tick", "--grant", "probe.total"]
    assert program(exe, *permitted, "255") == 255
    program(exe, *permitted, "256", error="capability_limit")
    exe = root / "cross"
    run(
        root,
        cli,
        "build",
        raw,
        "--root",
        kv.identity("cross"),
        "--native",
        links(resources, {"probe.new": 1, "probe.read": 1}, resources=2),
        "--exe",
        exe,
    )
    program(exe, "--grant", "probe.new", "--grant", "probe.read", error="native_resource")
    # Both normal return and a graph guard must run each outstanding
    # destructor once, in reverse order. No native side effect during build.
    track = {"params": ["u8"], "result": handle}
    tracked = operation(track, {"mode": "create", "resource": "marker"})
    tracked["effects"] = ["heap.allocate", "filesystem.write"]
    body = ["assert", ["arg", 0], 42]
    for byte in (66, 65):
        body = ["let", ["external", "probe.track", ["literal", "u8", byte]], body]
    cleanup = kv.create(
        "cleanup",
        {
            "interface": {"params": ["bool"], "result": "i64"},
            "effects": [],
            "capabilities": {"probe.track": track},
        },
        body,
    )
    kv.graph(cli, "apply", raw, "--allow-spec-changes", data={"changes": [cleanup]})
    exe = root / "cleanup"
    tracking = links({"probe.track": tracked}, {"probe.track": 2}, resources=2)
    run(
        root,
        cli,
        "build",
        raw,
        "--root",
        kv.identity("cleanup"),
        "--native",
        tracking,
        "--exe",
        exe,
    )
    log = root / "resource.log"
    assert not log.exists()
    assert program(exe, "--grant", "probe.track", "true") == 42
    assert log.read_bytes() == b"BA"
    program(exe, "--grant", "probe.track", "false", error="assertion")
    assert log.read_bytes() == b"BABA"
    policy = links({"probe.flip": operation(transform)}, {"probe.flip": 1})
    for fn in ["flip", "writer"]:
        exe = root / fn
        run(root, cli, "build", raw, "--root", kv.identity(fn), "--native", policy, "--exe", exe)
        program(
            exe, "--grant", "probe.flip", '{"code":0,"ready":true}', error="capability_response"
        )
        if fn == "flip":
            assert program(exe, "--grant", "probe.flip", '{"code":255,"ready":true}') == {
                "code": 255,
                "ready": False,
            }


def checked_lookup(value):
    # Scalar-only clients explicitly fail the activation after database cleanup.
    answer = ["local", 0]
    return [
        "let",
        ["call", kv.identity("main"), value],
        ["assert", ["is_ok", answer], ["unwrap", answer]],
    ]


def memory_interop(root, cli, app):
    # The graph can hold a loan across the call. Only a scalar length goes
    # to SQLite. Looking up the final byte still needs the live view.
    view = {"view": "bytes"}
    signature = {
        "interface": {"params": [view], "result": "i64"},
        "effects": ["memory"],
        "capabilities": kv.CAPS,
    }
    length = checked_lookup(["length", ["arg", 0]])
    body = ["let", length, ["at", ["arg", 0], ["sub", ["local", 0], 1]]]
    change = kv.create("last", signature, body)
    data = {"hex": "00ff1c"}
    replay = kv.test("last", [data], 28, kv.transcript(3))
    kv.graph(cli, "apply", app, "--allow-spec-changes", data={"changes": [change, replay]})
    exe = root / "last"
    build = [cli, "build", app, "--root", kv.identity("last"), "--native", root / "links.json"]
    # One 48-byte allocation header and the three payload bytes fill the arena.
    run(root, *build, "--exe", exe, "--policy", "tested", "--memory-bytes", "51")
    assert program(exe, *kv.GRANTS, json.dumps(data)) == 28
    assert program(exe, *kv.GRANTS, '{"hex":"ffff"}') == 255
    program(exe, *kv.GRANTS, '{"hex":"00000000"}', error="allocation")


def native_service(root, tools, app, exports):
    """Each TCP step can use a native library. It cannot inherit a resource."""
    with Client(tools / "graph-mcp", app, "--structured-only", "--allow-spec-changes") as client:
        call = client.call
        service_info = call("describe", topic="service")
        entry = service_info["entry"]
        entry["capabilities"] = kv.CAPS
        event_type = entry["interface"]["params"][0]
        action_type = entry["interface"]["result"]["record"]["action"]
        empty = service_info["start"]["peer"]
        event = ["arg", 0]
        listener, peer = ["field", event, "listener"], ["field", event, "peer"]

        def action(kind, handle=None, limit=0, timeout=0):
            return [
                "record",
                {
                    "kind": ["literal", action_type["record"]["kind"], kind],
                    "handle": handle or ["literal", event_type["record"]["peer"], empty],
                    "limit": limit,
                    "timeout_ms": timeout,
                },
            ]

        def on(kind):
            return ["eq", ["field", event, "kind"], ["literal", event_type["record"]["kind"], kind]]

        def step(write, after):
            expr = action("accept", listener, 0, 5000)
            for tag, result in [
                ("shutdown", action("stop")),
                ("start", action("bind")),
                ("bound", action("listen", listener, 64)),
                ("accepted", action("receive", peer, 1, 5000)),
                ("received", ["let", ["emit", write], action("send", peer, 0, 5000)]),
                ("sent", after),
                ("eof", action("close", peer)),
            ]:
                expr = ["if", on(tag), result, expr]
            return expr

        respond = step(checked_lookup(["byte", 0]), action("close", peer))
        entry["body"] = ["record", {"action": respond, "state": ["arg", 1]}]
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, name="service", kind="function", payload=entry)["id"]
        received = {
            **service_info["start"],
            "kind": "received",
            "peer": kv.HANDLE,
            "listener": {"generation": 2, "nonce": 85},
            "port": 8080,
            "size": 1,
        }
        call(
            "add_test",
            tx=tx,
            subject=fn,
            args=[received, 0],
            input="a",
            expected_output="a",
            replay=kv.transcript(97),
            expected={
                "action": {"kind": "send", "handle": kv.HANDLE, "limit": 0, "timeout_ms": 5000},
                "state": 0,
            },
        )
        call("commit", tx=tx)
        replayed = call("execute", id=fn, args=[received, 0], input="q", replay=kv.transcript(113))
        assert (
            replayed["stats"]["external_calls"] == 0 and replayed["stats"]["external_replayed"] == 4
        )

        # A previous step's handle is just data. Even the same connection
        # cannot use it to release a resource in a different activation.
        stale = copy.deepcopy(entry)
        typ = kv.CAPS["sqlite.open"]["result"]
        stale["interface"]["params"][1] = typ
        stale["interface"]["result"]["record"]["state"] = typ
        after = ["assert", ["call", exports["close"], ["arg", 1]], action("close", peer)]
        stale["body"] = [
            "record",
            {
                "action": step(["byte", 0], after),
                "state": ["if", on("received"), ["call", exports["open"]], ["arg", 1]],
            },
        ]
        tx = call("begin")["tx"]
        saved = call("create", tx=tx, name="saved", kind="function", payload=stale)["id"]
        call("commit", tx=tx)

    cli = tools / "graphc"
    binary = root / "service"
    command = [cli, "build", app, "--service"]
    run(root, *command, "--root", fn, "--exe", binary, error="service")
    command += ["--native", root / "links.json"]
    run(root, *command, "--root", fn, "--exe", binary)
    program(binary, "--listen", "127.0.0.1:0", error="capability_denied")
    metrics = {}
    with (
        service(
            binary,
            *kv.GRANTS,
            "--state-scope",
            "peer",
            "--concurrency",
            "16",
            "--workers",
            "2",
            "--max-connections",
            "16",
            metrics=metrics,
        ) as (_, target),
        contextlib.ExitStack() as stack,
    ):
        clients = [stack.enter_context(connect(target)) for _ in range(16)]
        for i, peer in enumerate(clients):
            peer.sendall(bytes([i]))
        for i, peer in enumerate(clients):
            assert drain(peer) == bytes([i])
    assert metrics["peak_workers"] == 2 and not metrics["overloads"]
    saved_exe = root / "saved"
    run(root, *command, "--root", saved, "--exe", saved_exe)
    with (
        service(
            saved_exe,
            *kv.GRANTS,
            "--max-connections",
            "1",
            failed=("native_resource", "step_failed"),
        ) as (_, target),
        connect(target) as peer,
    ):
        peer.sendall(b"x")
        assert drain(peer) == b"x"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    tools = args.bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work) / "sqlite"
        app, config, exports = published(root, tools, args.cc)
        sqlite_faults(root, tools / "graphc", args.cc, app)
        reject_links(root, tools / "graphc", app, config)
        semantic_native(root, tools, config)
        upgrades(root, tools / "graphc", app, config)
        memory_interop(root, tools / "graphc", app)
        native_service(root, tools, app, exports)
        lifetimes(root, tools / "graphc", app, config, exports)
        standalone(root, tools / "graphc", args.cc, app)
        # A linked command no longer needs the project, registry or adapter object.
        detached = (root / "lookup").rename(Path(work) / "detached")
        shutil.rmtree(root)
        assert program(detached, *kv.GRANTS, "1001") == {"ok": 1001}
        print("Native package, standalone service, replay and resource checks passed")


if __name__ == "__main__":
    main()
