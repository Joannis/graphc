"""Compile typed native lifetimes, then exercise only standalone children."""

import argparse
import copy
import json
import socket
import tempfile
from pathlib import Path

from native_bindings import Client, connect, drain, kv, program, run, save, service

HANDLE = {"record": {"generation": "u64", "nonce": "u64"}}
OPEN = ["external", "test.open"]
H = ["ref", "h"]
R = ["ref", "r"]
READ = ["external", "test.read", H, 0]
CLOSE = ["external", "test.close", H]
DISCARD = ["external", "test.discard", H]
RETAIN = ["external", "test.retain", H]
CAPS = {
    "test.open": {"params": [], "result": HANDLE},
    "test.close": {"params": [HANDLE], "result": "bool"},
    "test.discard": {"params": [HANDLE], "result": "bool"},
    "test.read": {"params": [HANDLE, "i64"], "result": "i64"},
    "test.retain": {"params": [HANDLE], "result": HANDLE},
    "test.destroyed": {"params": [], "result": "i64"},
}


def bind(root, tools, cc):
    cli = tools / "graphc"
    target = kv.graph(cli, "version")["target"]

    def adapter(pool):
        source = Path(__file__).with_name("lease_probe.c")
        if pool:
            copy_path = root / "pool.c"
            copy_path.write_text("#define TEST_POOL 1\n" + source.read_text())
            source = copy_path
        return kv.adapter(cc, source, root / ("pool.o" if pool else "owned.o"))

    ordinary, pooled = adapter(False), adapter(True)
    db = root / "lifetime.sqlite"
    count = 0

    def build(body, names, protocols=None, error=None, entry=None, uncached=False, returns="i64"):
        nonlocal count
        count += 1
        name = "case" + str(count)
        caps = {key: CAPS[key] for key in sorted(names)}
        payload = (
            copy.deepcopy(entry)
            if entry
            else {"interface": {"params": [], "result": returns}, "effects": "infer"}
        )
        payload["capabilities"] = caps
        kv.graph(
            cli,
            "apply",
            db,
            "--allow-spec-changes",
            data={"changes": [kv.create(name, payload, body)]},
        )
        operations = {}
        for key, sig in caps.items():
            mode = {"test.open": "create", "test.close": "release", "test.discard": "release"}.get(
                key, "borrow"
            )
            ownership = (
                {"mode": mode, "resource": "connection"} if key != "test.destroyed" else "value"
            )
            operations[key] = {
                "interface": sig,
                "ownership": ownership,
                "effects": ["random.read"] if key == "test.retain" else ["filesystem.read"],
            }
        contract = {
            "abi": "graphc.native/1",
            "library": "probe",
            "version": "1",
            "targets": [target],
            "assumptions": ["Trust the fixed descriptor fixture."],
            "operations": operations,
        }
        if entry:
            contract["options"] = ["socket"]
        binding = dict(
            pooled if entry else ordinary,
            contract=contract,
            libraries=[],
            library_dirs=[],
            grants=dict.fromkeys(caps, 8),
        )
        doc = {
            "format": "graphc.resource-links/1",
            "protocols": protocols or {},
            "target": target,
            "bindings": {"probe": binding},
            "max_resources": 2,
            "transport": None,
        }
        binary = root / name
        cmd = [
            cli,
            "build",
            db,
            "--root",
            kv.identity(name),
            "--native",
            save(root / "links.json", doc),
            "--exe",
            binary,
        ]
        if entry:
            cmd.append("--service")
        if uncached:
            cmd.append("--no-cache")
        report = run(root, *cmd, error=error)
        if error:
            assert not binary.exists()
            if error == "unreleased_resource":
                assert report["location"]["operation"] == "external", report
            return None
        assert report["native"]["format"] == "graphc.resource-resolution/1"
        return binary, [item for key in caps for item in ("--grant", key)], cmd, report

    def describe():
        with Client(tools / "graph-mcp", db, "--structured-only") as agent:
            return agent.call("describe", topic="service")["entry"]

    return build, describe


def checks(build):
    opened = ["bind", "h", OPEN]
    close = ["do", CLOSE]
    owner = ["using", "h", OPEN, CLOSE]
    basic = {"test.open", "test.close", "test.read"}
    build(["block", opened, ["return", READ]], basic - {"test.close"}, error="unreleased_resource")
    build(["block", opened, close, ["return", READ]], basic, error="resource_lifetime")
    forged = ["literal", HANDLE, {"generation": 1, "nonce": 7}]
    build(
        ["block", owner, ["return", ["external", "test.read", forged, 0]]],
        basic,
        error="resource_lifetime",
    )
    build(
        ["block", owner, ["return", ["field", H, "nonce"]]],
        basic - {"test.read"},
        error="resource_escape",
        returns="u64",
    )
    build(
        ["block", owner, ["return", READ]],
        basic,
        {"test.read": {"from": "idle", "typo": True}},
        error="resource_protocol",
    )
    scoped = ["block", owner, ["return", READ]]
    loop, permissions, _, _ = build(
        ["block", ["return", ["each", ["range", 0, 3], 0, scoped]]], basic
    )
    assert program(loop, *permissions) == 65
    # The destructor consumed its token even when it reports failure.
    # An explicit cleanup arm catches the error, and the next release starts clean.
    failed = ["block", [*owner, -21], ["return", ["external", "test.read", H, 121]]]
    for fresh in (False, True):
        pair, permissions, _, _ = build(
            ["let", failed, ["add", ["local", 0], scoped]], basic, uncached=fresh
        )
        assert program(pair, *permissions) == 44
    unhandled, permissions, _, _ = build(
        ["block", owner, ["return", ["external", "test.read", H, 121]]], basic
    )
    program(unhandled, *permissions, error="assertion")
    build(
        ["block", opened, close, close, ["return", 2]],
        basic - {"test.read"},
        error="resource_lifetime",
    )
    build(
        ["block", opened, ["return_if", ["eq", READ, 1], 1], close, ["return", 2]],
        basic,
        error="resource_join",
    )
    build(["block", opened, ["return", H]], {"test.open"}, error="resource_escape", returns=HANDLE)
    build(
        ["block", owner, ["return", READ]],
        basic,
        {
            "test.open": {"to": "idle"},
            "test.read": {"from": "idle", "to": "busy"},
            "test.close": {"from": "idle"},
        },
        error="resource_state",
    )
    body = ["block", owner, ["return_if", ["eq", READ, 65], 2], ["return", 1]]
    binary, grants, cmd, built = build(body, basic)
    assert program(binary, *grants) == 2
    path = binary.parent / "links.json"
    links = json.loads(path.read_text())
    links["protocols"] = {"test.close": {"from": "busy"}}
    save(path, links)
    for flags in ([], ["--no-cache"]):
        run(binary.parent, *cmd[:-1], binary.with_suffix(".bad"), *flags, error="resource_state")
    links["protocols"] = {}
    save(path, links)
    warm = run(binary.parent, *cmd[:-1], binary.with_suffix(".warm"))
    fresh = run(binary.parent, *cmd[:-1], binary.with_suffix(".fresh"), "--no-cache")
    assert built["native"] == warm["native"] == fresh["native"]
    assert built["artifact"] == warm["artifact"] == fresh["artifact"]
    assert warm["stats"]["query_reused"] and not fresh["stats"]["query_reused"]
    assert not warm["stats"]["compilation_executions"] and fresh["stats"]["compilation_executions"]
    shared = {"test.open": {"lifetime": "shared"}, "test.retain": {"retain": True}}
    retained = ["bind", "r", RETAIN]
    read = ["external", "test.read", R, 0]
    release = ["do", ["external", "test.close", R]]
    shared_ops = basic | {"test.retain"}
    build(
        ["block", opened, retained, close, ["return", read]],
        shared_ops,
        shared,
        error="unreleased_resource",
    )
    build(
        ["block", opened, retained, close, ["return", read]], shared_ops, error="resource_protocol"
    )
    build(
        ["block", opened, ["bind", "r", H], close, ["return", read]],
        basic,
        error="resource_lifetime",
    )
    build(
        ["block", opened, ["return", ["each", ["range", 0, 1], 0, ["if", CLOSE, 1, 0]]]],
        basic - {"test.read"},
        error="resource_join",
    )
    build(
        ["block", opened, retained, ["do", RETAIN], close, release, ["return", 1]],
        shared_ops - {"test.read"},
        shared,
        error="resource_limit",
    )
    build(
        ["block", opened, retained, ["do", read], close, release, ["return", 1]],
        shared_ops,
        {
            **shared,
            "test.open": {"lifetime": "shared", "to": "idle"},
            "test.read": {"from": "idle", "to": "busy"},
            "test.close": {"from": "idle"},
        },
        error="resource_state",
    )
    body = [
        "block",
        opened,
        retained,
        close,
        ["bind", "result", read],
        release,
        ["return", ["add", ["ref", "result"], ["external", "test.destroyed"]]],
    ]
    operations = shared_ops | {"test.destroyed"}
    build(body, operations, {"test.retain": {"retain": True}}, error="resource_lifetime")
    binary, flags, command, _ = build(body, operations, shared)
    links = json.loads(path.read_text())
    links["bindings"]["probe"]["contract"]["operations"]["test.retain"]["effects"] = []
    save(path, links)
    run(binary.parent, *command[:-1], binary.with_suffix(".bad"), error="native_contract")
    record = binary.with_suffix(".json")
    assert program(binary, *flags, "--record", record) == 66
    calls = json.loads(record.read_text())["calls"]
    first, second = [row["result"] for row in calls[:2]]
    assert first["generation"] != second["generation"]
    assert calls[2]["args"] == [first] and calls[3]["args"] == [second, 0]
    assert calls[4]["args"] == [second] and calls[5]["result"] == 1
    replay = run(binary.parent, command[0], "run", *command[2:5], "--replay", record, "--")
    assert replay["result"] == 66 and replay["stats"]["external_replayed"] == 6
    assert replay["stats"]["external_calls"] == 0


def pooled_service(build, entry):
    event = ["arg", 0]
    tag = entry["interface"]["params"][0]["record"]
    action_type = entry["interface"]["result"]["record"]["action"]["record"]

    def action(kind, field=None, limit=0, timeout=0):
        handle = (
            ["field", event, field] if field else ["literal", HANDLE, {"generation": 0, "nonce": 0}]
        )
        return [
            "record",
            {
                "handle": handle,
                "kind": ["literal", action_type["kind"], kind],
                "limit": limit,
                "timeout_ms": timeout,
            },
        ]

    read = ["external", "test.read", H, ["byte", 0]]
    value = [
        "block",
        ["lease", "h", OPEN, ["ne", ["outcome"], 0], CLOSE, DISCARD, 69],
        ["return_if", ["eq", ["byte", 0], 100], 0],
        ["return", read],
    ]
    step = action("accept", "listener", 0, 5000)
    for kind, response in (
        ("start", action("bind")),
        ("bound", action("listen", "listener", 16)),
        ("accepted", action("receive", "peer", 1, 5000)),
        ("received", ["let", ["emit", value], action("send", "peer", 0, 5000)]),
        ("sent", action("close", "peer")),
        ("shutdown", action("stop")),
    ):
        step = [
            "if",
            ["eq", ["field", event, "kind"], ["literal", tag["kind"], kind]],
            response,
            step,
        ]
    body = ["block", ["return", ["record", {"action": step, "state": ["arg", 1]}]]]
    policy = {
        "test.open": {"lifetime": "lease", "to": "idle"},
        "test.close": {"from": "idle"},
        "test.discard": {"discard": True},
    }
    exe, flags, _, _ = build(
        body, {"test.open", "test.read", "test.close", "test.discard"}, policy, entry=entry
    )
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
        path = str(exe.parent / "s")
        listener.bind(path)
        listener.listen(8)
        listener.settimeout(4)
        exercise(exe, flags, path)
        # Distinguish reuse from reopening by examining actual connections.
        # Discard, timeout and shutdown must each close their descriptor.
        for expected in [b"aa", b"ax", b"ay", b"a"]:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(4)
                assert drain(peer) == expected


def exercise(exe, flags, path):
    with service(
        exe,
        *flags,
        "--option",
        "socket",
        path,
        "--workers",
        "1",
        "--step-ms",
        "150",
        "--max-connections",
        "8",
        failed=("step_timeout",),
    ) as (_, target):
        for message, expected in [
            (b"a", b"A"),
            (b"a", b"B"),
            (b"d", b"\x00"),
            (b"a", b"A"),
            (b"x", b""),
            (b"a", b"A"),
            (b"y", b"E"),  # cleanup fails after offering an idle descriptor
            (b"a", b"A"),  # next request must reconnect
        ]:
            with connect(target) as client:
                client.sendall(message)
                assert drain(client) == expected, (message, expected)


def composition(root, tools, workspace, built, samples, policies):
    """Use the installed protocol while constructing and replaying a schedule."""
    project = root / "composed.sqlite"
    access = ["--allow-spec-changes", "--policy", "tested"]
    run(
        root,
        tools / "graphc",
        "package",
        "install",
        project,
        "--packages",
        built["sources"],
        "--locked",
        workspace / "graphc.workspace.lock",
        *access,
    )
    opened = {"capability": "probe.file.open", "args": [], "output": HANDLE}
    borrowed = {
        "capability": "probe.file.read",
        "args": [["step", 0], ["literal", "i64", 0]],
        "output": "i64",
    }
    closed = {"capability": "probe.file.close", "args": [["step", 0]], "output": "bool"}
    with Client(tools / "graph-mcp", project, *access, "--structured-only") as client:

        def compose(*steps, result_step=None):
            selection = {} if result_step is None else {"result_step": result_step}
            return client.call(
                "stdlib.compose",
                request={
                    "external": "native",
                    "trust_external": True,
                    "evidence": ["unit"],
                    "params": [],
                    "steps": steps,
                    "output": steps[selection.get("result_step", -1)]["output"],
                    **selection,
                },
            )

        if policies:
            for step in (None, 1):
                refused = compose(opened, borrowed, closed, result_step=step)
                assert not refused["changes"] and refused["status"] == "unknown", refused
                issue = refused["obligations"][0]
                assert issue["detail"]["reason"] == "requires_application_obligations", issue
            return
        for steps, reason in (
            ([opened, closed], "resource_state"),
            ([opened, borrowed], "unreleased_resource"),
            ([opened, borrowed, borrowed, closed], "resource_state"),
            ([opened, borrowed, closed, borrowed], "resource_lifetime"),
            ([opened], "resource_escape"),
        ):
            refused = compose(*steps)
            assert not refused["changes"] and refused["status"] == "unknown", refused
            issue = refused["obligations"][0]
            assert issue["code"] == "native_ownership" and issue["detail"]["reason"] == reason, (
                issue
            )
        default = compose(opened, borrowed, closed)
        assert default["status"] == "compatible" and default["package_resources_checked"]
        same = compose(opened, borrowed, closed, result_step=2)
        assert same["resolution"] == default["resolution"]
        stale = compose(opened, borrowed, closed, result_step=0)
        assert stale["status"] == "unknown" and not stale["changes"], stale
        assert stale["obligations"][0]["detail"]["reason"] == "resource_lifetime"
        plan = compose(opened, borrowed, closed, result_step=1)
        assert plan["status"] == "compatible" and plan["package_resources_checked"], plan
        assert plan["result_step"] == 1 and plan["entry"] != default["entry"]
        assert plan["resolution"]["manifest"]["format"] == "graphc.resolution/4"
        assert any(o["code"] == "operator_link_required" for o in plan["obligations"])
        tx = client.call("begin")["tx"]
        client.call("batch", tx=tx, changes=plan["changes"])
        rows = [("test." + label, args, value) for label, _, args, value in samples]
        replay = kv.recording({k: CAPS[k] for k, _, _ in rows}, rows)
        client.call(
            "add_test",
            tx=tx,
            subject=plan["entry"],
            args=[],
            expected=65,
            replay=replay,
        )
        client.call("commit", tx=tx)
        pinned = client.call("stdlib.compose", request={"resolution": plan["resolution"]})
        assert pinned["replayed"] and pinned["package_resources_checked"]
        assert pinned["result_step"] == pinned["selections"][0]["result_step"] == 1
        assert not pinned["changes"] and pinned["stats"]["test_executions"] == 0
        ran = client.call("execute", id=plan["entry"], args=[], replay=replay)
        assert ran["result"] == 65 and ran["stats"]["external_replayed"] == 3
        assert ran["stats"]["external_calls"] == 0


def application(root, tools, cc, policies=None):
    """Pinned package contracts are available before linking or granting I/O."""
    cli = tools / "graphc"
    workspace = root / "workspace"
    workspace.mkdir()
    run(workspace, cli, "package", "init", "probe.file", "--workspace", workspace)
    member = workspace / "probe.file"
    manifest = json.loads((member / "package.json").read_text())
    target = kv.graph(cli, "version")["target"]
    handle = {"generation": 1, "nonce": 7}
    ops = {}
    funcs = []
    tests = []
    exports = {}
    rules = {
        "open": {"lifetime": "owned", "to": "idle"},
        "read": {"from": "idle", "to": "read"},
        "close": {"from": "read"},
    }
    samples = [
        ("open", "create", [], handle),
        ("read", "borrow", [handle, 0], 65),
        ("close", "release", [handle], True),
    ]
    for label, mode, args, expected in samples:
        key = "test." + label
        signature = CAPS[key]
        ownership = {
            "mode": mode,
            "resource": "connection",
            "protocol": {"format": "graphc.resource/1", "rules": rules[label]},
        }
        ops[key] = {"interface": signature, "ownership": ownership, "effects": ["filesystem.read"]}
        if policies:
            ops[key]["obligations"] = policies[label]
        payload = {"interface": signature, "effects": "infer", "capabilities": {key: signature}}
        funcs.append(
            kv.create(label, payload, ["external", key, *[["arg", i] for i in range(len(args))]])
        )
        tests.append(
            kv.test(label, args, expected, kv.recording({key: signature}, [(key, args, expected)]))
        )
        exports[label] = kv.identity(label)
    contract = {
        "abi": "graphc.native/1",
        "library": "probe",
        "version": "1",
        "targets": [target],
        "assumptions": ["Trust the fixed descriptor fixture."],
        "operations": ops,
    }
    save(member / "package.json", dict(manifest, format="graphc.package/2", native=contract))
    save(member / "graph.json", {"changes": funcs})
    save(member / "tests.json", {"changes": tests})
    save(member / "exports.json", {"exports": exports})
    (member / "contracts.json").unlink()
    built = run(workspace, cli, "package", "build")
    composition(root, tools, workspace, built, samples, policies)
    app = root / "application"
    run(root, cli, "init", app, "--template", "command")
    run(app, cli, "add", "probe.file", "--packages", built["sources"])
    descriptor = json.loads((app / "graphc.app.json").read_text())
    if policies:
        descriptor.update(
            format="graphc.app/2", obligations={"format": "graphc.obligations/1", "operations": {}}
        )
    descriptor["imports"] = {label: ["probe.file", label] for label in exports}
    save(app / "graphc.app.json", descriptor)
    src = json.loads((app / "graph.json").read_text())
    sample = json.loads((app / "tests.json").read_text())

    def change(release):
        acquisition = ["bind", "h", ["call", "$open"]]
        if release:
            acquisition = ["using", "h", ["call", "$open"], ["call", "$close", H]]
        body = ["block", acquisition, ["return", ["call", "$read", H, 0]]]
        src["changes"][0]["args"]["payload"].update(body=body, effects="infer")
        save(app / "graph.json", src)
        calls = samples if release else samples[:-1]
        rows = [("test." + label, args, value) for label, _, args, value in calls]
        replay = kv.recording({k: CAPS[k] for k, _, _ in rows}, rows)
        sample["changes"][0]["args"].update(replay=replay, expected=65)
        save(app / "tests.json", sample)

    change(False)
    run(app, cli, "test", error="unreleased_resource")
    with Client(tools / "graph-mcp", None, "--project", app, "--structured-only") as agent:
        assert agent.call("app_preview", error=True)["error"] == "unreleased_resource"
    change(True)
    checked = run(app, cli, "test", "--locked")
    assert checked["package_resources_checked"] and checked["stats"]["external_calls"] == 0
    if policies:
        assert checked["semantic_obligations"]["peak_live"] == 1
        descriptor["obligations"]["operations"]["test.close"] = policies["read"]
        save(app / "graphc.app.json", descriptor)
        run(app, cli, "test", "--locked", error="obligation_policy")
        descriptor["obligations"]["operations"].clear()
        save(app / "graphc.app.json", descriptor)
    adapter = kv.adapter(cc, Path(__file__).with_name("lease_probe.c"), root / "app.o")
    binding = dict(
        adapter,
        package="probe.file",
        digest=built["members"][0]["digest"],
        libraries=[],
        library_dirs=[],
        grants=dict.fromkeys(ops, 1),
    )
    doc = {
        "format": "graphc.native-links/2",
        "target": target,
        "bindings": {"probe": binding},
        "max_resources": 1,
        "transport": None,
    }
    path = save(root / "pinned.json", doc)
    selected = run(app, cli, "build", "--locked", "--native", path)
    assert selected["native"]["protocols"] == {"test." + key: value for key, value in rules.items()}
    assert (
        program(
            Path(selected["binary"]),
            "--grant",
            "test.open",
            "--grant",
            "test.read",
            "--grant",
            "test.close",
        )
        == 65
    )
    conflict = dict(
        doc, format="graphc.resource-links/1", protocols={"test.close": {"from": "idle"}}
    )
    run(app, cli, "build", "--locked", "--native", save(path, conflict), error="resource_protocol")
    if policies:
        return

    # A checked consumer can supply additional rules for a legacy package
    # only if the launcher independently approves that exact policy.
    operation = {"format": "graphc.operation/1", "effect": "lifecycle"}
    policy = {
        "format": "graphc.obligations/1",
        "operations": {
            "test.open": dict(
                operation,
                start={"kind": "File", "state": "idle", "capacity": 1, "overflow": "reject"},
            ),
            "test.read": dict(operation, use={"kind": "File", "from": "idle", "to": "read"}),
            "test.close": dict(operation, use={"kind": "File", "from": "read", "finish": "close"}),
        },
    }
    checked = dict(descriptor, format="graphc.app/2", obligations=policy)
    save(app / "graphc.app.json", checked)
    report = run(app, cli, "obligations", "--locked")
    assert not report["written"] and report["semantic_obligations"]["peak_live"] == 1
    build = [cli, "build", "--locked", "--native", path]
    save(path, doc)
    run(app, *build, error="obligation_policy")
    approved = dict(
        doc,
        format="graphc.obligation-links/1",
        protocols={},
        entry=report["entry"],
        policy=report["semantic_obligations"]["policy"],
        obligations=policy,
    )
    for wrong in [dict(approved, policy="0" * 64), dict(approved, entry=kv.identity("open"))]:
        save(path, wrong)
        run(app, *build, error="obligation_policy")
    save(path, approved)
    selected = run(app, *build)
    assert selected["native"]["format"] == "graphc.obligation-resolution/2"
    assert selected["native"]["supplemented"] == sorted(ops)
    assert selected["native"]["policy"] == approved["policy"]
    for name, options in [("warm", []), ("fresh", ["--no-cache"])]:
        linked = run(
            app,
            cli,
            "build",
            selected["database"],
            "--native",
            path,
            "--policy",
            "tested",
            "--root",
            report["entry"],
            "--exe",
            root / name,
            *options,
        )
        assert linked["native"] == selected["native"]
        assert linked["artifact"] == selected["artifact"]
        assert linked["stats"]["external_calls"] == 0
        assert bool(linked["stats"]["test_executions"]) == bool(options)
    save(app / "graphc.app.json", descriptor)
    run(app, *build, error="obligation_policy")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        build, describe = bind(Path(work), args.bin.resolve(), args.cc)
        checks(build)
        pooled_service(build, describe())
        application(Path(work), args.bin.resolve(), args.cc)
