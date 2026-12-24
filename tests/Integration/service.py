"""Build a native GraphC service via MCP and exercise it in separate processes."""

import argparse
import contextlib
import http.client
import json
import os
import select
import signal
import socket
import subprocess
import sys
import tempfile
from pathlib import Path

EXAMPLES = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(EXAMPLES))
sys.path.insert(0, str(EXAMPLES / "stdlib"))
from agent import Client
from bounds import two_words
from service_load import exercise
from web_server import PAGE, SEND_MS, send_requirements

BLOCK = "0123456789abcdef" * 64
REPEATS = 8192


def run(cwd, *argv, error=None):
    raw = subprocess.run(
        argv, cwd=cwd, stdin=subprocess.DEVNULL, capture_output=True, timeout=240, check=False
    )
    if error:
        assert raw.returncode and not raw.stdout, (argv, raw.returncode, raw.stdout[:300])
        failure = json.loads(raw.stderr)
        assert failure["error"] == error, (argv, failure)
        return failure
    assert raw.returncode == 0, (argv, raw.stderr[:600], raw.stdout[:2000])
    return json.loads(raw.stdout)


@contextlib.contextmanager
def service(
    binary, *args, host="127.0.0.1", port=0, failed=(), metrics=None, stdin=subprocess.DEVNULL
):
    endpoint = f"[{host}]:{port}" if ":" in host else f"{host}:{port}"
    with subprocess.Popen(
        [binary, "--listen", endpoint, *args],
        cwd=binary.parent,
        # The macOS sanitizer runtime looks up /usr/bin/atos on PATH.
        env={"PATH": "/usr/bin:/bin"},
        stdin=stdin,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        start_new_session=True,
    ) as process:
        try:
            assert select.select([process.stdout], [], [], 8)[0], "no readiness event"
            first = process.stdout.readline()
            assert first, (process.poll(), process.stderr.read()[:500])
            ready = json.loads(first)
            assert (
                ready["event"] == "listening"
                and ready["host"] == host
                and 0 < ready["port"] <= 65535
                and (not port or ready["port"] == port)
            )
            yield process, (host, ready["port"])
            if process.poll() is None and "--max-connections" not in args:
                process.terminate()
            output, err = process.communicate(timeout=8)
            assert process.returncode == 0, (process.returncode, output, err[:500])
            assert [json.loads(row)["error"] for row in err.splitlines()] == list(failed), err
            stopped = json.loads(output)
            assert stopped["event"] == "stopped"
            if metrics is not None:
                metrics.update(stopped)
            if "--max-connections" in args:
                assert stopped["connections"] == int(args[args.index("--max-connections") + 1])
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=5)


def connect(endpoint):
    return socket.create_connection(endpoint, timeout=8)


def drain(conn):
    data = bytearray()
    while block := conn.recv(65536):
        data += block
    return bytes(data)


def raw(endpoint, fragments):
    with connect(endpoint) as conn:
        for i, part in enumerate(fragments):
            conn.sendall(part)
            # A complete request is sufficient. The client never half-closes.
            if i + 1 < len(fragments):
                assert not select.select([conn], [], [], 0.035)[0]
        return drain(conn)


def request(endpoint, method, path, code=200, *, body=None, chunked=False):
    with contextlib.closing(http.client.HTTPConnection(*endpoint, timeout=8)) as client:
        client.request(method, path, body=body, encode_chunked=chunked)
        response = client.getresponse()
        data = response.read()
        assert response.status == code, (response.status, method, path, data[:80])
        assert response.getheader("Connection") == "close" and response.will_close
        size = int(response.getheader("Content-Length"))
        assert not data if method == "HEAD" else len(data) == size
        return data, size, response.getheader("Content-Type")


def web(binary):
    root = binary.parent
    for flags in [
        (),
        ("--listen", "localhost:8080"),
        ("--listen", "127.0.0.1:65536"),
        ("--listen", "127.0.0.1:-1"),
        ("--listen", "127.0.0.1:0", "--listen", "127.0.0.1:0"),
        ("--listen", "127.0.0.1:0", "--state", "bad"),
        ("--listen", "127.0.0.1:0", "--max-connections", "0"),
        ("--listen", "127.0.0.1:0", "--step-ms", "1e4"),
        ("--listen", "127.0.0.1:0", "--connection-ms", "60001"),
        *[
            ("--listen", "127.0.0.1:0", *options)
            for options in [
                ("--concurrency", "0"),
                ("--concurrency", "4097"),
                ("--workers", "2"),
                ("--concurrency", "4", "--workers", "2"),
                ("--state-scope", "peer", "--workers", "2"),
                ("--state-scope", "peer", "--state-scope", "shared"),
                ("--state-scope", "global"),
                ("--concurrency", "32", "--workers", "17", "--state-scope", "peer"),
                ("--buffer-bytes", "1073741825"),
                ("--peer-bytes", "16777217"),
                ("--shutdown-ms", "0"),
            ]
        ],
    ]:
        run(root, binary, *flags, error="usage")
    with service(binary, "--state", "98") as (_, endpoint):
        run(root, binary, "--listen", f"{endpoint[0]}:{endpoint[1]}", error="bind")
        page = PAGE.encode()
        html = "text/html; charset=utf-8"
        assert request(endpoint, "GET", "/?ignored") == (page, len(page), html)
        assert request(endpoint, "HEAD", "/") == (b"", len(page), html)
        assert request(endpoint, "GET", "/count")[0] == b"100"
        assert request(endpoint, "GET", "/missing", 404)[0] == b""
        assert request(endpoint, "GET", "/%63ount", 404)[0] == b""
        data = bytes(range(256)) * 256
        assert request(endpoint, "POST", "/echo", body=data) == (
            data,
            len(data),
            "application/octet-stream",
        )
        chunks = [b"\x00\r\n\xff", b"header: value", data[:12000]]
        assert request(endpoint, "POST", "/echo", body=chunks, chunked=True)[0] == b"".join(chunks)
        message = raw(
            endpoint,
            [b"POST /echo HT", b"TP/1.1\r", b"\nHost: local\r\nContent-Length: 4\r\n\r\nx", b"yz!"],
        )
        assert message == (
            b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/octet-stream\r\n"
            b"Content-Length: 4\r\n\r\nxyz!"
        )
        for field, code in [
            (b"Content-Length: 65537", 413),
            (b"Content-Length: -1", 400),
            (b"Content-Length: 3\r\nContent-Length: 3", 400),
            (b"Transfer-Encoding: chunked\r\nContent-Length: 0", 400),
            (b"Expect: 100-continue", 417),
            (b"Host: example", 400),
        ]:
            reply = raw(endpoint, [b"POST /echo HTTP/1.1\r\nHost: x\r\n" + field + b"\r\n\r\n"])
            assert reply.startswith(f"HTTP/1.1 {code} ".encode()) and reply.endswith(
                b"Content-Length: 0\r\n\r\n"
            )
        # Send much more than fits the first receive. The client must still see
        # the early rejection before the server retires the connection.
        assert request(endpoint, "POST", "/echo", 413, body=b"x" * 1048576)[0] == b""
        assert request(endpoint, "GET", "/count")[0] == b"113"
        assert request(endpoint, "GET", "/echo?%00x%FF+a%2520")[0] == b"\x00x\xff+a%20"
        assert request(endpoint, "HEAD", "/echo?%00%2B+")[1] == 3
        assert request(endpoint, "GET", "/echo?%G", 400)[0] == b""
        html_message = raw(
            endpoint, [b"GET / HTTP/1.1\r\nHost: test\r\nx-request-id:  abc  \r\n\r\n"]
        )
        assert html_message.endswith(b"\r\nX-Request-ID: abc\r\n\r\n" + page)
    with service(binary, "--max-connections", "1", port=endpoint[1]) as (_, endpoint):
        assert request(endpoint, "GET", "/count")[0] == b"0"
    with service(binary, "--connection-ms", "600", "--max-connections", "3") as (_, endpoint):
        with connect(endpoint) as idle:
            idle.sendall(b"GET")
            assert not idle.recv(1)
        with connect(endpoint) as short:
            short.sendall(b"GET / HTTP/1.1\r\n")
            short.shutdown(socket.SHUT_WR)
            assert not short.recv(1)
        assert request(endpoint, "GET", "/count")[0] == b"0"
    with service(binary) as (process, endpoint), connect(endpoint) as conn:
        conn.sendall(b"GET /")
        assert not select.select([conn], [], [], 0.08)[0]
        process.send_signal(signal.SIGINT)
        assert not conn.recv(1)
        assert process.wait(timeout=3) == 0
    if socket.has_ipv6:
        try:
            with socket.socket(socket.AF_INET6) as ipv6:
                ipv6.bind(("::1", 0))
        except OSError:
            return
        with service(binary, "--max-connections", "1", host="::1") as (_, endpoint):
            assert request(endpoint, "GET", "/count")[0] == b"0"


def build(root, tools):
    cli = tools / "graphc"
    first = run(root, cli, "init", "--jobs", "2")
    db = Path(first["database"])
    assert first["installed"] == 11
    inner = root / "nested"
    inner.mkdir()
    authored = run(inner, sys.executable, EXAMPLES / "web_server.py", "--bin", tools)
    assert authored["stats"]["test_executions"] == 6 and not authored["stats"]["external_calls"]
    binary = root / "web"
    warm = run(inner, cli, "build", "--service", "--policy", "tested", "--exe", binary)
    assert warm["service"] == "graphc.service/1" and warm["entry"] == authored["entry"]
    assert warm["snapshot"] == authored["snapshot"]
    assert warm["stats"]["test_executions"] == warm["stats"]["compilation_executions"] == 0
    fresh = run(root, cli, "build", db, "--service", "--no-cache", "--exe", root / "fresh")
    assert fresh["artifact"] == warm["artifact"]
    assert fresh["stats"]["compilation_executions"] == fresh["units"] > 0
    with service(root / "fresh", "--max-connections", "1") as (_, endpoint):
        assert request(endpoint, "GET", "/")[0] == PAGE.encode()
    path = root / "refused"
    run(root, cli, "build", db, "--service", error="usage")
    run(root, cli, "run", db, "--service", error="usage")
    run(root, cli, "build", "--service", "--entry", "std.net.bind", "--exe", path, error="service")
    run(
        root,
        cli,
        "build",
        "-O2",
        "--service",
        "--entry",
        "std.net.bind",
        "--exe",
        path,
        error="service",
    )
    assert not path.exists()
    revise(root, tools, db, warm)
    return binary, db


def revise(root, tools, db, original):
    """A same-length template change must invalidate the entry, not its imported library."""
    updated = PAGE.replace("Hello", "Howdy")
    assert updated != PAGE and len(updated.encode()) == len(PAGE.encode())
    with Client(tools / "graph-mcp", db, "--structured-only", "--policy", "tested") as client:
        call = client.call
        tx = call("begin")["tx"]
        fn = original["entry"]
        sites = call("expressions", id=fn, tx=tx, operation="emit_text")
        assert sites["total"] == 1
        edit = {"expression_id": sites["items"][0]["expression_id"], "body": ["emit_text", updated]}
        call("mutate", id=fn, tx=tx, edits=[edit], if_revision=sites["revision"])
        checked = call("verify", tx=tx)["stats"]
        assert checked["test_executions"] == 6 and checked["compilation_executions"] == 1, checked
        assert not checked["solver_checks"]
        call("commit", tx=tx)
    binary = root / "updated"
    build = [tools / "graphc", "build", db, "--service", "--exe"]
    warm = run(root, *build, binary, "--policy", "tested")
    assert warm["artifact"] != original["artifact"] and warm["executable"] != original["executable"]
    assert warm["stats"]["test_executions"] == warm["stats"]["compilation_executions"] == 0
    fresh = run(root, *build, root / "updated-fresh", "--no-cache")
    assert fresh["artifact"] == warm["artifact"]
    for path in (binary, root / "updated-fresh"):
        with service(path, "--max-connections", "1") as (_, endpoint):
            assert request(endpoint, "GET", "/")[0] == updated.encode()


def lifecycle(root, tools, db):
    """Keep the previous handle in application state to test socket retirement."""
    with Client(
        tools / "graph-mcp", db, "--structured-only", "--policy", "tested", "--allow-spec-changes"
    ) as client:
        call = client.call
        info = call("describe", topic="service")
        assert info["limits"]["max_inline_state_slots"] == 57
        assert info["limits"]["max_connection_steps"] == 4096
        assert info["limits"]["max_concurrency"] == 4096
        assert info["limits"]["max_workers"] == 16
        assert "--state-scope" in info["scheduling"]
        assert "network.transmit" in info["supervisor_effects"]
        entry = info["entry"]
        found = call("stdlib.find", **send_requirements(entry, SEND_MS))
        assert found["total"] == 1 and found["items"][0]["key"] == "net.send"
        assert found["items"][0]["checks"]["contract"]["status"] == "compatible"
        assert found["stats"]["test_executions"] == found["stats"]["solver_checks"] == 0
        for timeout in (0, info["limits"]["max_timeout_ms"] + 1):
            rejected = call("stdlib.find", **send_requirements(entry, timeout))
            assert not rejected["items"]
        event = entry["interface"]["params"][0]
        handle = event["record"]["peer"]
        state = {"record": {"count": "i64", "previous": handle}}
        entry["effects"] = ["input", "output"]
        entry["interface"]["params"][1] = state
        entry["interface"]["result"]["record"]["state"] = state

        def net(name, *args):
            item = call("stdlib.describe", capability="net." + name)["items"][0]
            return ["call", item["subject"], *args]

        def on(label):
            return [
                "eq",
                ["field", ["arg", 0], "kind"],
                ["literal", event["record"]["kind"], label],
            ]

        peer = ["field", ["arg", 0], "peer"]
        saved = ["field", ["arg", 1], "previous"]
        count = ["field", ["arg", 1], "count"]

        def key(char):
            return ["eq", ["byte", 0], ord(char)]

        # A computationally expensive but bounded step exercises cancellation.
        n = ["local", 0]
        slow = [
            "fold",
            16777216,
            16777216,
            ["byte", 0],
            ["fold", 256, 256, n, ["rem", ["add", ["mul", n, 65537], ["local", 1]], 65521]],
        ]
        nonce = ["add", ["field", peer, "nonce"], ["literal", "u64", 1]]
        altered = ["with", peer, "nonce", nonce]
        current = ["if", key("l"), ["field", ["arg", 0], "listener"], peer]
        target = ["if", key("@"), saved, ["if", key("f"), altered, current]]
        send = net("send", target, 2000)
        write = [
            "let",
            ["emit", count],
            [
                "if",
                key("!"),
                ["assert", False, send],
                ["if", key("?"), net("close", peer), ["if", key("s"), ["let", slow, send], send]],
            ],
        ]
        large = [
            "let",
            ["fold", REPEATS, REPEATS, 0, ["emit_text", BLOCK]],
            net("send", peer, ["if", key("t"), 400, 5000]),
        ]
        reply = ["if", ["or", key("t"), key("d")], large, write]
        reply = ["if", key("e"), net("receive", peer, 16, 300), reply]
        fragment = ["and", key("r"), ["eq", ["input_length"], 1]]
        reply = ["if", fragment, net("receive", peer, 1, 5000), reply]
        on_eof = ["let", ["emit", ["byte", 0]], net("send", peer, 2000)]
        entry["body"] = [
            "record",
            {
                "action": [
                    "if",
                    on("received"),
                    ["if", key("q"), net("stop"), reply],
                    ["if", on("eof"), on_eof, net("advance", ["arg", 0])],
                ],
                "state": [
                    "if",
                    on("received"),
                    ["record", {"count": ["add", count, 1], "previous": peer}],
                    ["arg", 1],
                ],
            },
        ]
        start = info["start"]
        initial = {"count": 65, "previous": start["peer"]}
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, kind="function", name="raw", payload=entry)["id"]
        call(
            "add_test",
            tx=tx,
            subject=fn,
            args=[start, initial],
            input="",
            expected_output="",
            expected={
                "state": initial,
                "action": {"handle": start["peer"], "limit": 0, "kind": "bind", "timeout_ms": 0},
            },
        )
        call("commit", tx=tx)
        # The same action is just deterministic data in the ordinary worker.
        simulated = call("execute", id=fn, args=[start, initial], input="")
        assert simulated["result"]["action"]["kind"] == "bind"
        assert simulated["stats"]["external_calls"] == 0
    binary = root / "tcp"
    run(root, tools / "graphc", "build", db, "--root", fn, "--service", "--exe", binary)
    concurrent_peers(binary, json.dumps(initial))
    failures = ["service_action"] * 3 + [
        "assertion",
        "step_failed",
        "service_action",
        "step_timeout",
    ]
    with service(binary, "--state", json.dumps(initial), "--step-ms", "350", failed=failures) as (
        proc,
        endpoint,
    ):
        assert raw(endpoint, [b"n"]) == b"A"
        # Stale, altered or wrong-role handle, guard, output without send and CPU limit.
        # Each must discard the entire output and leave the last valid state.
        for key_byte in b"@fl!?s":
            assert raw(endpoint, [bytes([key_byte])]) == b""
        assert raw(endpoint, [b"n"]) == b"B"
        assert raw(endpoint, [b"q"]) == b""
        assert proc.wait(timeout=4) == 0

    with service(binary, "--state", json.dumps(initial), "--max-connections", "3") as (_, endpoint):
        # A half-close leaves the request snapshot available for a final send.
        with connect(endpoint) as conn:
            conn.sendall(b"e")
            conn.shutdown(socket.SHUT_WR)
            assert drain(conn) == b"e"
        # The per-receive timeout applies even when the lifetime is much longer.
        assert raw(endpoint, [b"e"]) == b""
        assert raw(endpoint, [b"n"]) == b"C"

    expected = BLOCK.encode() * REPEATS
    # Force backpressure. When the short send deadline expires, the next
    # connection must see the committed counter and no bytes from this one.
    with (
        service(binary, "--state", json.dumps(initial)) as (_, endpoint),
        socket.socket() as stalled,
    ):
        stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8192)
        stalled.settimeout(8)
        stalled.connect(endpoint)
        stalled.sendall(b"t")
        assert select.select([stalled], [], [], 3)[0]
        assert raw(endpoint, [b"n"]) == b"B"
        prefix = drain(stalled)
        assert 0 < len(prefix) < len(expected) and expected.startswith(prefix)

    # Signal during an in-flight response. Drain the whole stream before
    # shutdown, even when it takes several writes to the socket.
    with (
        service(binary, "--state", json.dumps(initial)) as (proc, endpoint),
        connect(endpoint) as reader,
    ):
        reader.sendall(b"d")
        first = reader.recv(1024)
        assert first
        proc.terminate()
        assert first + drain(reader) == expected
        assert proc.wait(timeout=4) == 0


def concurrent_peers(binary, state):
    shared = ["--state", state, "--concurrency", "2"]
    private = [*shared, "--state-scope", "peer", "--workers", "2"]
    metrics = {}
    # Do not accept beyond the granted window. A client making progress
    # occupies the next slot even while an earlier peer is idle.
    with (
        service(binary, *shared, "--max-connections", "3", metrics=metrics) as (_, target),
        connect(target) as idle,
        connect(target) as fast,
        connect(target) as waiting,
    ):
        waiting.sendall(b"n")
        assert not select.select([waiting], [], [], 0.08)[0]
        fast.sendall(b"n")
        assert drain(fast) == b"A"
        assert drain(waiting) == b"B"
        idle.sendall(b"n")
        assert drain(idle) == b"C"
    assert metrics["peak_peers"] == 2 and metrics["peak_workers"] == 1

    # Shared handlers run one at a time even with many ready requests.
    with (
        service(
            binary,
            "--state",
            state,
            "--concurrency",
            "32",
            "--max-connections",
            "32",
            metrics=metrics,
        ) as (_, target),
        contextlib.ExitStack() as stack,
    ):
        peers = [stack.enter_context(connect(target)) for _ in range(32)]
        for peer in peers:
            peer.sendall(b"n")
        assert sorted(drain(p) for p in peers) == [bytes([i]) for i in range(65, 97)]
    assert metrics["peak_workers"] == 1

    # A previous handle remains live, but belongs to another task. A
    # blocked send cannot prevent a new peer from completing an exchange.
    with (
        service(binary, *shared, failed=["service_action"]) as (_, target),
        socket.socket() as stalled,
    ):
        stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8192)
        stalled.settimeout(8)
        stalled.connect(target)
        stalled.sendall(b"d")
        assert select.select([stalled], [], [], 3)[0]
        assert raw(target, [b"@"]) == b""
        assert raw(target, [b"n"]) == b"B"
        assert drain(stalled) == BLOCK.encode() * REPEATS

    # A private task can hold updates across fragments, but cannot leak
    # them to a sibling or the next peer admitted into the same slot.
    with service(binary, *private) as (_, target), connect(target) as fragmented:
        fragmented.sendall(b"r")
        assert not select.select([fragmented], [], [], 0.08)[0]
        assert raw(target, [b"n"]) == b"A"
        fragmented.sendall(b"n")
        assert drain(fragmented) == b"B"
        assert raw(target, [b"n"]) == b"A"

    with (
        service(
            binary, *private, "--step-ms", "1200", failed=["step_timeout"], metrics=metrics
        ) as (_, target),
        connect(target) as busy,
    ):
        busy.sendall(b"s")
        assert not select.select([busy], [], [], 0.1)[0]
        assert raw(target, [b"n"]) == b"A"
        assert not select.select([busy], [], [], 0)[0]
        assert drain(busy) == b""
        assert raw(target, [b"n"]) == b"A"
    assert metrics["peak_workers"] == 2 and metrics["timeouts"] == 1

    for budget in ["--buffer-bytes", "--peer-bytes"]:
        with service(binary, *shared, budget, "16", metrics=metrics) as (_, target):
            assert raw(target, [b"d"]) == b""
            # A discarded output must also roll back its tentative shared state.
            assert raw(target, [b"n"]) == b"A"
        assert metrics["overloads"] == 1 and metrics["peak_buffer_bytes"] <= 16

    # Charge all retained inputs together, then free the original reservation.
    with service(binary, *private, "--buffer-bytes", "1", metrics=metrics) as (_, target):
        with connect(target) as holding:
            holding.sendall(b"r")
            assert not select.select([holding], [], [], 0.1)[0]
            assert raw(target, [b"n"]) == b""
            holding.shutdown(socket.SHUT_WR)
            assert drain(holding) == b"r"
        assert raw(target, [b"n"]) == b"A"
    assert metrics["overloads"] == 1 and metrics["peak_buffer_bytes"] == 1

    # A signal cancels pending reads. The global grace period also bounds
    # an in-flight compute step even when its own deadline is much later.
    with (
        service(
            binary,
            *private,
            "--shutdown-ms",
            "150",
            "--step-ms",
            "60000",
        ) as (process, target),
        connect(target) as busy,
        connect(target) as idle,
    ):
        busy.sendall(b"s")
        assert not select.select([busy], [], [], 0.1)[0]
        process.terminate()
        assert process.wait(timeout=3) == 0
        assert not idle.recv(1) and not busy.recv(1)


def collections(root, tools, db):
    """Keep more than a frame of bytes across connections and roll back failed steps."""
    data = bytes(range(96))
    initial = {"log": {"hex": data.hex()}, "label": "history"}
    with Client(
        tools / "graph-mcp", db, "--structured-only", "--policy", "tested", "--allow-spec-changes"
    ) as client:
        call = client.call
        info = call("describe", topic="service")
        entry = info["collection_entry"]
        event = entry["interface"]["params"][0]
        entry["interface"]["params"][1] = {"mut": {"record": {"log": "bytes", "label": "string"}}}
        net = call("packages", name="std.net", verbose=True)["items"][0]["exports"]
        source = ["field", ["arg", 1], "log"]
        received = [
            "eq",
            ["field", ["arg", 0], "kind"],
            ["literal", event["record"]["kind"], "received"],
        ]
        peer = ["field", ["arg", 0], "peer"]
        reply = [
            "if",
            ["eq", ["byte", 0], 63],
            ["call", net["close"], peer],
            ["call", net["send"], peer, 3000],
        ]
        append = ["mut", source, ["extend", ["local", 0], ["input_view"]]]
        record = [
            "let",
            append,
            ["let", ["emit_bytes", source], ["assert", ["ne", ["byte", 0], 33], reply]],
        ]
        entry["body"] = ["if", received, record, ["call", net["advance"], ["arg", 0]]]
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, kind="function", name="history", payload=entry)["id"]
        active = {
            **info["start"],
            "kind": "received",
            "peer": {"generation": 2, "nonce": 12},
            "listener": {"generation": 1, "nonce": 8},
            "port": 5555,
            "size": 1,
        }
        call(
            "add_test",
            tx=tx,
            subject=fn,
            args=[active, initial],
            input="a",
            expected_output={"hex": (data + b"a").hex()},
            expected={"kind": "send", "handle": active["peer"], "limit": 0, "timeout_ms": 3000},
        )
        call("commit", tx=tx)
    binary = root / "history"
    run(root, tools / "graphc", "build", db, "--root", fn, "--service", "--exe", binary)
    run(root, binary, "--listen", "127.0.0.1:0", error="usage")
    run(root, binary, "--listen", "127.0.0.1:0", "--state", "{}", error="usage")
    failures = ["assertion", "step_failed", "service_action"]
    with service(
        binary, "--state", json.dumps(initial), "--max-connections", "4", failed=failures
    ) as (_, endpoint):
        assert raw(endpoint, [b"a"]) == data + b"a"
        assert raw(endpoint, [b"!"]) == b""
        assert raw(endpoint, [b"?"]) == b""
        assert raw(endpoint, [b"b"]) == data + b"ab"

    # Every private task owns its packed state. Neither committed data, a
    # failed guard nor a recycled slot can change any later peer's seed.
    with service(
        binary,
        "--state",
        json.dumps(initial),
        "--concurrency",
        "4",
        "--workers",
        "2",
        "--state-scope",
        "peer",
        failed=["assertion", "step_failed"],
    ) as (_, endpoint):
        with connect(endpoint) as a, connect(endpoint) as b:
            a.sendall(b"a")
            b.sendall(b"b")
            assert drain(b) == data + b"b"
            assert drain(a) == data + b"a"
        assert raw(endpoint, [b"!"]) == b""
        assert raw(endpoint, [b"c"]) == data + b"c"


def pinned_budget(root, tools, db):
    """The host must respect the memory assumption on a selected callee."""
    with Client(tools / "graph-mcp", db, "--structured-only", "--allow-spec-changes") as client:
        call = client.call
        words = call("stdlib.compose", request=two_words())
        assert words["status"] == "compatible" and words["domain"] == {"memory_bytes": 50}
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=words["changes"])
        entry = call("describe", topic="service")["entry"]
        event = entry["interface"]["params"][0]
        net = call("packages", name="std.net", verbose=True)["items"][0]["exports"]
        received = [
            "eq",
            ["field", ["arg", 0], "kind"],
            ["literal", event["record"]["kind"], "received"],
        ]
        write = ["call", words["entry"], ["literal", "u16", 4660], ["literal", "u16", 43981]]
        send = ["call", net["send"], ["field", ["arg", 0], "peer"], 2000]
        action = ["if", received, ["let", write, send], ["call", net["advance"], ["arg", 0]]]
        entry["body"] = ["record", {"action": action, "state": ["arg", 1]}]
        fn = call("create", tx=tx, kind="function", name="words", payload=entry)["id"]
        call("commit", tx=tx)

    cli = tools / "graphc"
    for flags in ([], ["--no-cache"]):
        for subject, mode in ((words["entry"], []), (fn, ["--service"])):
            path = root / "short"
            run(
                root,
                cli,
                "build",
                db,
                "--root",
                subject,
                *mode,
                *flags,
                "--exe",
                path,
                "--memory-bytes",
                "49",
                error="stale_resolution",
            )
            assert not path.exists()
        binary = root / ("words-fresh" if flags else "words")
        linked = run(
            root,
            cli,
            "build",
            db,
            "--root",
            fn,
            "--service",
            *flags,
            "--exe",
            binary,
            "--memory-bytes",
            "50",
        )
        assert linked["resolutions"][0]["entry"] == words["entry"] and linked["memory_bytes"] == 50
        with service(binary, "--max-connections", "1") as (_, endpoint):
            assert raw(endpoint, [b"x"]) == bytes.fromhex("1234abcd")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    tools = args.bin.resolve()
    with tempfile.TemporaryDirectory() as deploy:
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            binary, db = build(root, tools)
            standalone = binary.rename(Path(deploy) / "standalone")
            lifecycle(root, tools, db)
            collections(root, tools, db)
            pinned_budget(root, tools, db)
        # Serve the original page after removing the entire project.
        web(standalone)
        # Simulate the longer scheduling delays seen on CI runners without
        # reducing the simultaneous-peer or response requirements.
        result = exercise(standalone, admission_delay=0.045)
        assert 1 < result["peak_workers"] <= 4
        print(json.dumps(result))
        print("GraphC service ready, HTTP/1.1 round trips and shutdown passed")


if __name__ == "__main__":
    main()
