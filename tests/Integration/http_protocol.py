"""Exercise the HTTP graph independently of the TCP host, on synthetic byte fixtures."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path
from urllib.parse import quote_from_bytes

EXAMPLES = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(EXAMPLES))
from agent import Client


def binary(data):
    return {"hex": data.hex()}


class Http:
    def __init__(self, client):
        self.client = client
        self.call = client.call
        packages = self.call("packages", name="std.http", verbose=True)
        self.exports = packages["items"][0]["exports"]

    def rows(self, name, inputs):
        outputs = []
        for i in range(0, len(inputs), 80):
            answer = self.call("execute", id=self.exports[name], inputs=inputs[i : i + 80])
            assert answer["stats"]["jit_links"] == 1 and not answer["stats"]["external_calls"]
            outputs.extend(answer["results"])
        assert len(outputs) == len(inputs)
        return outputs

    def execute(self, name, *args, error=False, **options):
        return self.call("execute", id=self.exports[name], args=args, error=error, **options)


def framed(data, rng):
    # Split the bytes independently of either GraphC parser pass.
    pieces = []
    i = 0
    while i < len(data):
        chunk = data[i : i + rng.randint(1, 63)]
        pieces.append(f"{len(chunk):X}\r\n".encode() + chunk + b"\r\n")
        i += len(chunk)
    return b"".join(pieces) + b"0\r\n\r\n"


def round_trips(http):
    rng = random.Random(92173)
    packets = []
    bodies = []
    expected = []
    tags = []
    paths = []
    decoded_paths = []
    queries = []
    for i in range(96):
        payload = rng.randbytes(0 if i < 2 else rng.randrange(1, 510))
        method = b"POST" if i % 3 else b"PATCH"
        segment = rng.randbytes(6)
        decoded_paths.append(binary(b"/v1/" + segment))
        raw = b"/v1/" + quote_from_bytes(segment, safe="").encode()
        query = b"q=" + str(i).encode() + b"&q=two%26three"
        target = raw + b"?" + query
        line = method + b" " + target + b" HTTP/1.1\r\n"
        host = b"HoSt:\t[::1]:8000\r\n" if i % 3 else b"Host: example.test\r\n"
        tag = b"value-" + str(i).encode()
        prefix = line + host + b"X-Tag:  \t"
        fields = prefix + tag + b"\t\r\nX-Tag: last\r\n"
        if i % 2:
            fields += b"tRANSFER-eNCODING: ChUnKeD\r\n"
            wire = framed(payload, rng)
        else:
            fields += f"content-length: {len(payload):05}\r\n".encode()
            wire = payload
        head = fields + b"\r\n"
        packets.append(binary(head + wire))
        bodies.append(binary(payload))
        paths.append(raw.decode())
        queries.append(binary(query))
        tags.append({"start": len(prefix), "count": len(tag)})
        expected.append(
            {
                "status": 200,
                "head": False,
                "chunked": bool(i % 2),
                "length": len(payload),
                "fields_at": len(line),
                "method_end": len(method),
                "body_at": len(head),
                "path_end": len(method) + 1 + len(raw),
                "target_end": len(method) + 1 + len(target),
            }
        )
    parsed = http.rows("parse", [[packet, 512] for packet in packets])
    assert parsed == [{"ok": request} for request in expected]
    pairs = list(map(list, zip(packets, expected, strict=True)))
    assert http.rows("body", pairs) == bodies
    assert http.rows("path", pairs) == decoded_paths
    assert http.rows("query", pairs) == queries
    assert http.rows("header", [[*row, "x-TAG"] for row in pairs]) == [{"ok": tag} for tag in tags]
    assert all(
        http.rows(
            "route", [[*row, "POST" if i % 3 else "PATCH", paths[i]] for i, row in enumerate(pairs)]
        )
    )
    assert not any(http.rows("route", [[*row, "GET", "/"] for row in pairs]))
    # Every prefix of these messages must remain uncommitted.
    for index in (2, 3):
        data = bytes.fromhex(packets[index]["hex"])
        prefixes = [[binary(data[:i]), 512] for i in range(len(data))]
        assert all(r == {"error": 0} for r in http.rows("parse", prefixes))


def limits(http):
    start = b"POST / HTTP/1.1\r\nHost: localhost\r\n"
    chunked = start + b"Transfer-Encoding: chunked\r\n\r\n"
    fixed = start + b"Content-Length: 3\r\n\r\n"

    def head_bytes(size):
        return start + b"X: " + b"z" * (size - len(start) - 7) + b"\r\n\r\n"

    tests = [
        (b"GET / HTTP/1.1\r\n\r\n", 400),
        (b"GET / HTTP/1.1\nHost: local\n\n", 400),
        (b"GET /bad%QZ HTTP/1.1\r\nHost: x\r\n\r\n", 400),
        (b"GET /x#q HTTP/1.1\r\nHost: x\r\n\r\n", 400),
        (b"GET / HTTP/1.0\r\nHost: x\r\n\r\n", 505),
        (b"GET /" + b"a" * 8192 + b" HTTP/1.1\r\nHost: x\r\n\r\n", 414),
        (b"GET /" + b"a" * 8191 + b" HTTP/1.1\r\nHost: x\r\n\r\n", 200),
        (start + b"X: abc\x01\r\n\r\n", 400),
        (start + b" bad: name\r\n\r\n", 400),
        (start + b"Foo : name\r\n\r\n", 400),
        (start + b"X: a\r\n\tmore\r\n\r\n", 400),
        (start + b"X: a\rX\r\n\r\n", 400),
        (start + b"Content-Length: 0\r\n\r\n", 200),
        (start + b"content-length: 18446744073709551616\r\n\r\n", 413),
        (start + b"Content-Length: 2\r\nContent-Length: 2\r\n\r\n", 400),
        (start + b"Transfer-Encoding: chunked\r\nContent-Length: 1\r\n\r\n", 400),
        (start + b"Transfer-Encoding: gzip\r\n\r\n", 400),
        (start + b"Content-Length: 4\r\n\r\n", 413),
        (start + b"X:\r\n" * 100 + b"\r\n", 431),
        (start + b"X:\r\n" * 99 + b"\r\n", 200),
        (head_bytes(16384), 200),
        (head_bytes(16385), 431),
        (fixed + b"..", 0),
        (fixed + b"xyz", 200),
        (fixed + b"xyzx", 400),
        (chunked + b"0\r\n\r\n", 200),
        (chunked + b"0\r\nX-Tag: value\r\n\r\n", 400),
        (chunked + b"1;ext\r\na\r\n0\r\n\r\n", 400),
        (chunked + b"4", 413),
        (chunked + b"1\r\na\r\n3", 413),
        (chunked + b"1\r\na\r\n0\r\n\r", 0),
        (chunked + b"1\r\nb\r\n0\r\n\r\nx", 400),
        (chunked + b"1\r\na\n0\r\n\r\n", 400),
        (chunked + b"2\r\nab\r\n1\r\nc\r\n0\r\n\r\n", 200),
    ]
    rows = http.rows("parse", [[binary(data), 3] for data, _ in tests])
    for (data, status), row in zip(tests, rows, strict=True):
        if status == 200:
            assert row["ok"]["status"] == 200, (data[:100], row)
        else:
            assert row == {"error": status}, (data[:100], status, row)
    empty = start + b"X: \t \r\n\r\n"
    data = binary(empty)
    record = http.execute("parse", data, 0)["result"]["ok"]
    assert http.execute("header", data, record, "x")["result"] == {
        "ok": {"start": len(empty) - 4, "count": 0},
    }
    assert http.execute("header", data, record, "absent")["result"] == {"error": "not_found"}
    incomplete = record | {"status": 0}
    assert http.execute("header", data, incomplete, "x")["result"] == {"error": "invalid_request"}
    # Never index with a stale request offset. The cursor may move only
    # to the next complete field or the terminating blank line.
    invalid = [
        [data, record | {field: value}, "host"]
        for field in ("method_end", "path_end", "target_end", "fields_at", "body_at", "length")
        for value in (-(2**63), -1, 2**63 - 1, len(empty) + 1)
    ]
    invalid.extend(
        [
            [data, record | {"fields_at": record["fields_at"] + 1}, "host"],
            [data, record | {"fields_at": record["body_at"] - 1}, "host"],
            [data, record | {"body_at": record["fields_at"]}, "host"],
            [data, record | {"target_end": record["method_end"]}, "host"],
            [binary(empty[:-1]), record, "host"],
            [binary(empty.replace(b"Host:", b"Host ")), record, "host"],
        ]
    )
    assert http.rows("header", invalid) == [{"error": "invalid_request"}] * len(invalid)
    later = record | {"fields_at": empty.index(b"X:")}
    assert http.execute("header", data, later, "x")["result"]["ok"]["count"] == 0
    assert http.execute("header", data, later, "host")["result"] == {"error": "not_found"}
    end = record | {"fields_at": record["body_at"] - 2}
    assert http.execute("header", data, end, "x")["result"] == {"error": "not_found"}
    assert http.execute("route", data, incomplete, "GET", "/", error=True)["error"] == "assertion"
    mib = 1024 * 1024
    maximum = 10 * mib
    for bound in (-1, maximum + 1):
        assert http.execute("parse", binary(fixed), bound)["result"] == {"error": -1}
    for size, limit, error in (
        (mib + 1, mib, 413),
        (mib + 1, maximum, 0),
        (maximum, maximum, 0),
        (maximum + 1, maximum, 413),
    ):
        head = start + f"Content-Length: {size}\r\n\r\n".encode()
        assert http.execute("parse", binary(head), limit)["result"] == {"error": error}
    # Upload only once. The request input can exceed an MCP frame.
    for n in (1048576, 1048577):
        head = start + f"Content-Length: {n}\r\n\r\n".encode()
        token = http.client.upload(head if n > 1048576 else head + b"x" * n)
        row = http.execute("read_request", 1048576, input_digest=token)["result"]
        if n == 1048576:
            assert row["ok"]["status"] == 200
        else:
            assert row == {"error": 413}
    too_many = chunked + b"0" * 65536 + b"\r\n\r\n"
    assert http.execute("parse", binary(too_many), 3)["result"] == {"error": 413}


def body_probe(http, prefix, limit):
    client, exports = http.client, http.exports
    packet = prefix + b'Content-Length: 2\r\n\r\nab'
    result_type = {'record': {'length': 'i64', 'first': 'i64', 'last': 'i64', 'host_start': 'i64'}}
    wire = ['input_view']
    owner = ['local', 1]
    body = ['call', exports['body'], wire, ['unwrap', ['local', 0]]]
    header = ['call', exports['header'], wire, ['unwrap', ['local', 1]], ['literal', {'string': 40}, 'host']]
    values = ['record', {'length': ['length', owner], 'first': ['at', owner, 0],
                         'last': ['at', owner, ['sub', ['length', owner], 1]],
                         'host_start': ['field', ['unwrap', ['local', 0]], 'start']}]
    extract = ['let', body, ['let', header, ['assert', ['is_ok', ['local', 0]], values]]]
    entry = {'interface': {'params': ['i64'], 'result': result_type}, 'effects': ['input', 'memory'],
             'body': ['let', ['call', exports['read_request'], ['arg', 0]],
                      ['assert', ['is_ok', ['local', 0]], extract]]}
    tx = client.call('begin')['tx']
    target = client.call('create', tx=tx, kind='function', name='read-body-and-host-header', payload=entry)['id']
    expected = {'length': 2, 'first': ord('a'), 'last': ord('b'), 'host_start': prefix.index(b'local')}
    client.call('add_test', tx=tx, subject=target, input={'hex': packet.hex()},
                args=[limit], expected=expected)
    client.call('commit', tx=tx)
    return target



def expanded_bodies(http):
    limit = 10 * 1024 * 1024
    prefix = b"PATCH /x HTTP/1.1\r\nHost: local\r\n"
    probe = body_probe(http, prefix, limit)
    payload = b"X" + b"\x00" * (limit - 2) + b"Y"
    fixed = prefix + f"Content-Length: {len(payload)}\r\n\r\n".encode() + payload
    chunked = (prefix + b"Transfer-Encoding: chunked\r\n\r\n" + f"{len(payload):x}\r\n".encode()
               + payload + b"\r\n0\r\n\r\n")
    expected = {"length": limit, "first": ord("X"), "last": ord("Y"), "host_start": prefix.index(b"local")}
    for packet in (fixed, chunked):
        digest = http.client.upload(packet)
        answer = http.call("execute", id=probe, args=[limit], input_digest=digest)
        assert answer["result"] == expected and not answer["stats"]["external_calls"]
        assert http.execute("read_request", 1024 * 1024, input_digest=digest)["result"] == {"error": 413}


def encodings(http):
    data = bytes(range(256))
    escaped = quote_from_bytes(data, safe="").encode()
    assert http.execute("url_decode", binary(escaped))["result"] == binary(data)
    for text in (b"%", b"a%z", b"%1%", b"%xxA", b"%%20"):
        assert not http.execute("valid_percent", binary(text))["result"]
        assert http.execute("url_decode", binary(text), error=True)["error"] == "assertion"
    for name, value in [
        ("", b""),
        ("x y", b"t"),
        ("Content-length", b"4"),
        ("trAnsfer-ENCODING", b"chunked"),
        ("upgrade", b"h2c"),
        ("Test", b"a\r\nb"),
        ("Test", b"\x00"),
    ]:
        failure = http.execute("write_header", name, binary(value), error=True)
        assert failure["error"] == "assertion" and "output" not in failure
    for status, size in [(2033, 1), (200, -1), (204, 6), (304, 42)]:
        assert (
            http.execute("response_head", status, "html", size, error=True)["error"] == "assertion"
        )
    assert (
        http.execute("write_header", "X-Demo", binary(b"yes"))["output"]["data"]
        == "X-Demo: yes\r\n"
    )
    answer = http.execute("respond", 200, "binary", binary(data), False)
    wire = bytes.fromhex(answer["output"]["data"]["hex"])
    assert wire == (
        b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/octet-stream\r\n"
        b"Content-Length: 256\r\n\r\n" + data
    ) and answer["result"] == len(wire)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    tools = parser.parse_args().bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        initial = json.loads(subprocess.check_output(
            [tools / "graphc", "init", work, "--jobs", "2"], timeout=240))
        with Client(tools / "graph-mcp", initial["database"], "--structured-only") as client:
            http = Http(client)
            round_trips(http)
            limits(http)
            expanded_bodies(http)
            encodings(http)
        print("HTTP framing, limits, binary round trips and URL decoding passed")


if __name__ == "__main__":
    main()
