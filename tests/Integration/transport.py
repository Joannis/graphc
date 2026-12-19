"""Pin a package transport, verify without I/O and exercise a separate service."""

import argparse
import json
import socket
import subprocess
import tempfile
import time
from pathlib import Path
from uuid import NAMESPACE_URL, uuid5

from native_bindings import kv, program, save
from service import Client, connect, drain, run, service

SPEC = ["--allow-spec-changes", "--policy", "tested"]


def identity(name):
    return str(uuid5(NAMESPACE_URL, "graphc:test.transport/" + name))


def install(root, tools, *, wrappers=None):
    cli = tools / "graphc"
    module = identity("module")
    library, app = root / "library.sqlite", root / "app.sqlite"
    store, sources = root / "catalog", root / "sources.json"
    contract = {
        "abi": "graphc.transport/1",
        "library": "fixture",
        "version": "1",
        "capability": "fixture.accept",
        "effects": ["filesystem.write", "network.receive", "network.transmit"],
        "targets": [run(root, cli, "version")["target"]],
        "assumptions": ["The fixture is an unencrypted local test stream."],
        "options": ["log"],
    }
    if wrappers is not None:
        contract["wrappers"] = wrappers
    manifest = {
        "format": "graphc.package/3",
        "name": "example.stream",
        "module": module,
        "version": "1.0.0",
        "dependencies": {},
        "transport": contract,
    }
    with Client(tools / "graph-mcp", library, *SPEC, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        sig = {"interface": {"params": ["i64"], "result": "bool"}, "effects": []}
        complete = call(
            "create",
            tx=tx,
            kind="function",
            name="complete",
            payload={**sig, "body": ["eq", ["arg", 0], 2]},
        )["id"]
        call("add_test", tx=tx, subject=complete, args=[2], expected=True)
        exports = {"complete": {**sig, "target": complete}}
        call(
            "create",
            tx=tx,
            id=module,
            kind="module",
            payload={"format": "graphc.exports/1", "interface": {"exports": exports}},
        )
        call("commit", tx=tx)
    path = save(root / "package.json", manifest)
    release = run(
        root,
        cli,
        "package",
        "pack",
        library,
        "--store",
        store,
        "--manifest",
        path,
        "--policy",
        "tested",
    )["release"]
    run(root, cli, "package", "index", store, "--config", sources)
    project = {
        "format": "graphc.package/1",
        "name": "example.main",
        "version": "1.0.0",
        "dependencies": {"example.stream": "^1.0.0"},
    }
    run(
        root,
        cli,
        "package",
        "install",
        app,
        "--packages",
        sources,
        "--manifest",
        save(root / "app.json", project),
        *SPEC,
    )
    with Client(tools / "graph-mcp", app, *SPEC, "--structured-only") as client:
        call = client.call
        selected = call("packages", name="example.stream")["items"][0]
        assert selected["transport"]["capability"] == contract["capability"]
        assert selected["transport"]["options"] == ["log"] and "manifest" not in selected
        assert selected["digest"] == release["digest"]
        item = call("packages", name="example.stream", verbose=True)["items"][0]
        assert item["manifest"] == manifest
        info = call("describe", topic="service")
        assert info["limits"]["default_handshake_ms"] == 5000
        assert info["limits"]["max_seed_json_bytes"] == 1048576
        handler(call, info, item["exports"]["complete"])

    # A new option requires an independent trust decision, even with
    # byte-identical exported code and a compatible semantic version.
    changed = {**manifest, "version": "1.1.0", "transport": {**contract, "options": ["key"]}}
    run(
        root,
        cli,
        "package",
        "pack",
        library,
        "--store",
        store,
        "--manifest",
        save(path, changed),
        "--policy",
        "tested",
    )
    updated = root / "updated.json"
    run(root, cli, "package", "index", store, "--config", updated)
    status = run(root, cli, "package", "status", app)
    for flags in ([], ["--no-cache"]):
        run(
            root,
            cli,
            "package",
            "update",
            app,
            "--packages",
            updated,
            *SPEC,
            *flags,
            error="package_interface",
        )
        assert run(root, cli, "package", "status", app) == status
    return app, release


def handler(call, info, complete):
    entry = info["entry"]
    event, state = ["arg", 0], ["arg", 1]
    tags = entry["interface"]["params"][0]["record"]
    kinds = entry["interface"]["result"]["record"]["action"]["record"]["kind"]
    listener, peer = ["field", event, "listener"], ["field", event, "peer"]
    null = ["literal", tags["peer"], info["start"]["peer"]]

    def action(kind, handle=null, limit=0, timeout=0):
        return [
            "record",
            {
                "kind": ["literal", kinds, kind],
                "handle": handle,
                "limit": limit,
                "timeout_ms": timeout,
            },
        ]

    read = action("receive", peer, 1, 2000)
    write = [
        "let",
        ["emit", ["add", ["byte", 0], state]],
        ["let", ["emit", ["byte", 1]], action("send", peer, 0, 2000)],
    ]
    reply = ["if", ["call", complete, ["input_length"]], write, read]
    body = action("accept", listener, 0, 5000)
    for tag, result in [
        ("start", action("bind")),
        ("bound", action("listen", listener, 8)),
        ("accepted", read),
        ("received", reply),
        ("sent", action("close", peer)),
        ("eof", action("close", peer)),
        ("shutdown", action("stop")),
    ]:
        body = [
            "if",
            ["eq", ["field", event, "kind"], ["literal", tags["kind"], tag]],
            result,
            body,
        ]
    entry["body"] = ["record", {"action": body, "state": state}]
    tx = call("begin")["tx"]
    fn = call("create", tx=tx, name="main", kind="function", payload=entry)["id"]
    received = {
        "kind": "received",
        "port": 8080,
        "peer": {"generation": 2, "nonce": 4},
        "listener": {"generation": 1, "nonce": 11},
        "size": 1,
    }
    send = {"kind": "send", "handle": received["peer"], "limit": 0, "timeout_ms": 2000}
    call(
        "add_test",
        tx=tx,
        subject=fn,
        args=[received, 1],
        input="ax",
        expected_output="bx",
        expected={"action": send, "state": 1},
    )
    call("commit", tx=tx)
    assert call("execute", id=fn, args=[received, 1], input="ax")["output"]["data"] == "bx"


def build(root, tools, cc):
    app, release = install(root, tools)
    cli = tools / "graphc"
    binding = {
        **kv.adapter(cc, Path(__file__).with_suffix(".c"), root / "fixture.o"),
        "package": "example.stream",
        "digest": release["digest"],
        "libraries": [],
        "library_dirs": [],
    }
    links = {
        "format": "graphc.native-links/2",
        "target": run(root, cli, "version")["target"],
        "max_resources": 0,
        "bindings": {},
        "transport": binding,
    }
    config = root / "links.json"
    command = [cli, "build", app, "--native", config, "--policy", "tested"]
    for change, code in [
        ({"package": "other"}, "capability_denied"),
        ({"digest": "0" * 64}, "capability_denied"),
        ({"sha256": "0" * 64}, "native_digest"),
        ({"object": "relative.o"}, "native_links"),
        ({"library_dirs": ["."]}, "native_links"),
        ({"library_dirs": [str(root / "absent")]}, "native_links"),
        ({"libraries": ["-bad"]}, "native_links"),
        ({"config": "/ungranted"}, "native_links"),
    ]:
        save(config, {**links, "transport": {**binding, **change}})
        run(root, *command, "--service", "--exe", root / "bad", error=code)
        assert not (root / "bad").exists()
    save(config, links)
    run(root, *command, "--exe", root / "bad", error="native_links")
    command.append("--service")
    binaries = []
    results = []
    for name, flags in [("first", []), ("warm", []), ("fresh", ["--no-cache"])]:
        path = root / name
        report = run(root, *command, *flags, "--exe", path)
        receipt = report["native"]
        assert receipt["format"] == "graphc.native-resolution/2"
        assert receipt["transport"]["contract"] == release["manifest"]["transport"]
        assert str(root) not in json.dumps(receipt)
        stats = report["stats"]
        assert stats["external_calls"] == 0 and report["link_executions"] == 1
        if name == "warm":
            assert stats["compilation_executions"] == stats["test_executions"] == 0
        if name == "fresh":
            assert stats["test_executions"] > 0
        results.append((report["artifact"], receipt))
        binaries.append(path)
    assert results[0] == results[1] == results[2]
    # The graph artifact stays valid when the operator changes the search path.
    save(config, {**links, "transport": {**binding, "library_dirs": [str(root)]}})
    changed = run(root, *command, "--exe", root / "changed")
    assert changed["artifact"] == results[0][0]
    assert changed["native"]["digest"] != results[0][1]["digest"]
    assert changed["stats"]["test_executions"] == 0
    return binaries


def exercise(root, binaries):
    log = root / "events"
    grant = ["--grant", "fixture.accept"]
    option = ["--option", "log", log]
    args = [*grant, *option]
    binary = binaries[0]
    listen = ["--listen", "127.0.0.1:0"]
    for flags in [
        grant,
        option,
        args + grant,
        args + option,
        args + ["--grant", "other"],
        grant + ["--option", "log", "relative"],
        grant + ["--option", "other", log],
    ]:
        program(binary, *flags, *listen, error="capability_denied")
    program(binary, *args, *listen, "--handshake-ms", "0", error="usage")
    program(binary, *grant, "--option", "log", root, *listen, error="transport_setup")
    for data in (b"", b"1\x00", b"1 2", b"2" + b" " * 1048576):
        result = subprocess.run(
            [binary, *args, *listen, "--state", "-"],
            input=data,
            capture_output=True,
            timeout=8,
            check=False,
        )
        assert (
            result.returncode
            and not result.stdout
            and json.loads(result.stderr)["error"] == "usage"
        )
    assert not log.exists()
    for path in binaries:
        metrics = {}
        with tempfile.TemporaryFile() as seed:
            seed.write(b"1\n")
            seed.seek(0)
            with (
                service(
                    path,
                    *args,
                    "--max-connections",
                    "1",
                    "--state",
                    "-",
                    stdin=seed,
                    metrics=metrics,
                ) as (_, target),
                connect(target) as sock,
            ):
                sock.sendall(b"!ax")
                assert sock.recv(1) == b"?"
                sock.sendall(b"+")
                assert drain(sock) == b"bx"
        assert log.read_text() == "CORWSXD"
        assert metrics["handshakes"] == metrics["peak_established"] == 1
        assert metrics["transport_errors"] == metrics["peer_aborts"] == metrics["timeouts"] == 0

    metrics = {}
    with service(
        binary,
        *args,
        "--max-connections",
        "3",
        "--handshake-ms",
        "250",
        metrics=metrics,
    ) as (_, target):
        with connect(target) as silent:
            assert drain(silent) == b""
        with connect(target) as refused:
            refused.sendall(b"x")
            assert drain(refused) == b""
        with connect(target) as short:
            short.sendall(b"!a")
            short.shutdown(socket.SHUT_WR)
            assert drain(short) == b""
    assert log.read_text() == "COXOXORXD"
    assert metrics["handshakes"] == metrics["timeouts"] == 1
    assert metrics["transport_errors"] == metrics["peer_aborts"] == 1

    # Cancel an open handshake. No graph step owns the adapter resource.
    with service(binary, *args) as (process, target), connect(target):
        until = time.monotonic() + 3
        while log.read_text() != "CO" and time.monotonic() < until:
            time.sleep(0.01)
        assert log.read_text() == "CO"
        process.terminate()
        process.wait(timeout=5)
    assert log.read_text() == "COXD"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        exercise(root, build(root, args.bin.resolve(), args.cc))
    print("Transport package, grants, retries, cancellation and reproducibility passed")


if __name__ == "__main__":
    main()
