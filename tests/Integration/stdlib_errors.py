"""Checked standard library APIs through the public compiler, MCP and execution worker."""

import argparse
import base64
import json
import math
import random
import subprocess
import sys
import tempfile
from pathlib import Path

from standard_library import EXAMPLES, MAX, MIN, NAMES, binary
from standard_library import Client as CLI

sys.path.insert(0, str(EXAMPLES.parent))
sys.path.insert(0, str(EXAMPLES))
from agent import Client
from verified import document


def exported(call):
    symbols = {}
    packages = call("packages", verbose=True)["items"]
    assert {item["name"] for item in packages} == NAMES
    for item in packages:
        package = item["name"]
        version = "3.1.0" if package in ("std.http", "std.encoding") else "3.0.0"
        assert item["version"] == version and item["direct"]
        symbols.update({package[4:] + "." + label: key for label, key in item["exports"].items()})
    return symbols


def reject_unhandled(call, ids):
    divide = ["call", ids["math.divide"], 1, ["arg", 0]]
    previous = ["local", 0]
    for body in (
        ["let", divide, 0],
        ["unwrap", divide],
        ["let", divide, ["if", ["is_ok", previous], ["unwrap", divide], 0]],
        ["let", divide, ["if", ["is_ok", previous], 1, ["unwrap", previous]]],
    ):
        payload = {
            "interface": {"params": ["i64"], "result": "i64"},
            "effects": [],
            "body": body,
        }
        change = {
            "op": "graph.create",
            "args": {"id": "$unchecked", "kind": "function", "payload": payload},
        }
        failed = call("preview", changes=[change], error=True)
        assert failed["error"] == "unchecked_result" and failed["location"]["field"] == "body", (
            failed
        )


def exact(value):
    return {"ok": value} if MIN <= value <= MAX else {"error": "overflow"}


def arithmetic_and_search(call, ids):
    rng = random.Random(8272)
    boundary = [MIN, MIN + 1, -2, -1, 0, 1, 2, MAX - 1, MAX]
    pairs = [[x, y] for x in boundary for y in boundary]
    pairs += [[rng.randint(MIN, MAX), rng.randint(MIN, MAX)] for _ in range(90)]

    def rows(name, args, expected):
        reply = call("execute", id=ids[name], inputs=args)
        assert reply["results"] == expected, (name, reply["results"][:8], expected[:8])

    def quotient(x, y):
        if not y:
            return {"error": "division_by_zero"}
        return exact((1 if x * y >= 0 else -1) * (abs(x) // abs(y)))

    rows("math.checked_add", pairs, [exact(x + y) for x, y in pairs])
    rows("math.checked_sub", pairs, [exact(x - y) for x, y in pairs])
    rows("math.checked_mul", pairs, [exact(x * y) for x, y in pairs])
    rows("math.divide", pairs, [quotient(x, y) for x, y in pairs])
    rows("math.gcd", pairs, [exact(math.gcd(x, y)) for x, y in pairs])
    rows("time.between", pairs, [exact(y - x) for x, y in pairs])
    rows("time.after", pairs, [exact(x + y) for x, y in pairs])
    for unit, name in [(10**9, "seconds"), (10**6, "milliseconds"), (1000, "microseconds")]:
        lo, hi = -((-MIN) // unit), MAX // unit
        values = [lo - 1, lo, -1, 0, 1, hi, hi + 1]
        rows("time." + name, [[x] for x in values], [exact(x * unit) for x in values])
    for op in (min, max):
        data = [[], [0], [1, 0, -1, 0], [MIN, 5, MAX], [7, 7]]
        for suffix in ("_index", "_of"):
            rows(
                "math." + op.__name__ + suffix,
                [[xs] for xs in data],
                [
                    {"ok": xs.index(op(xs)) if suffix == "_index" else op(xs)}
                    if xs
                    else {"error": "empty"}
                    for xs in data
                ],
            )
    rows("math.sum", [[[]], [[MAX, 1, -1]]], [{"ok": 0}, {"error": "overflow"}])
    rows(
        "math.mean",
        [[[]], [[4, 2]], [[MIN, -1]]],
        [{"error": "empty"}, {"ok": 3.0}, {"error": "overflow"}],
    )
    rows("math.variance", [[[]], [[3]]], [{"error": "empty"}, {"ok": 0.0}])
    rows("resource.after_release", [[1], [0]], [{"ok": 0}, {"error": "invalid_count"}])
    rows("resource.after_retain", [[63], [64]], [{"ok": 64}, {"error": "capacity_exceeded"}])
    rows(
        "collections.lower_bound",
        [[[2, 1], 0], [[], 1], [[1, 2], 3]],
        [{"error": "unsorted"}, {"ok": 0}, {"ok": 2}],
    )
    rows("collections.index_of", [[[], 5], [[5, 5], 5]], [{"error": "not_found"}, {"ok": 0}])
    rows("collections.first_below", [[[4], 4], [[4, 2], 3]], [{"error": "not_found"}, {"ok": 1}])
    rows("testing.first_failure", [[[]], [[False, False]]], [{"error": "all_passed"}, {"ok": 0}])
    rows(
        "string.find",
        [["ab", "x"], ["", ""], ["αab", "a"]],
        [{"error": "not_found"}, {"ok": 0}, {"ok": 1}],
    )
    for op in ("string.parse_i64", "json.parse_i64"):
        cases = [MIN - 1, *boundary, MAX + 1]
        rows(op, [[str(n)] for n in cases], [exact(n) for n in cases])
    rows("json.parse_bool", [["false"], ["False"]], [{"ok": False}, {"error": "invalid_syntax"}])
    rows("string.ascii_window", [[[]], [[0]], [[255]]], [{"ok": ""}, {"ok": "\0"}, {"error": 4}])
    for op in ("http.hex_digit", "encoding.hex_value"):
        digits = "0123456789ABCDEFabcdef"
        rows(
            op,
            [[x] for x in range(128)],
            [
                {"ok": int(chr(x), 16)} if chr(x) in digits else {"error": "invalid_digit"}
                for x in range(128)
            ],
        )


def checked_composition(call):
    # No capability IDs are supplied. Every stage must have unit and proof
    # evidence, and the final theorem covers every possible input snapshot.
    request = document()
    planned = call("stdlib.compose", request=request, verbose=True)
    assert planned["status"] == "compatible" and not planned["obligations"], planned
    assert [s["key"] for s in planned["steps"]] == [
        "io.small_file",
        "string.ascii_window",
        "json.parse_id",
        "json.validate_record",
    ]
    assert planned["resolution"]["manifest"]["format"] == "graphc.resolution/5"
    assert planned["resources"]["allocations"]["upper"] == 0
    assert {e["status"] for e in planned["evidence"]} == {"passed", "proven"}
    assert all(len(s["evidence"]) >= 2 for s in planned["resolution"]["manifest"]["steps"])
    repeated = call("stdlib.compose", request=request, verbose=True)
    assert repeated["resolution"] == planned["resolution"]
    for stats in (repeated["stats"], repeated["plan_stats"]):
        assert stats["solver_checks"] == stats["test_executions"] == 0
    tx = call("begin")["tx"]
    call("batch", tx=tx, changes=planned["changes"])
    assert call("commit", tx=tx)["ok"]
    for source, expected in (
        (b'{"id":7}', {"ok": {"id": 7}}),
        (b'{"id":07}', {"error": 1}),
        (b'{"id":8}', {"error": 2}),
        (b'{"id":1000}', {"error": 3}),
        (b'{"id":\xff}', {"error": 4}),
        (b"\xff" * 11, {"error": 3}),
        (b"", {"error": 1}),
    ):
        actual = call("execute", id=planned["entry"], args=[7, 7], input=binary(source))
        assert actual["result"] == expected, (source, actual)
    return planned


def tape(caps, *calls):
    return {
        "format": "graphc.replay/1",
        "capabilities": caps,
        "calls": [
            {"case": 0, "name": next(iter(caps)), "args": args, "result": value}
            for args, value in calls
        ],
    }


def install_observers(call, ids):
    # Observe the caller's buffer after the borrow ends. An error must
    # leave its existing contents intact even after a successful first block.
    changes = []
    cases = {
        "encoding.hex_decode_checked": ([""], 0, "!"),
        "encoding.base64_decode_checked": ([""], 0, "!"),
        "encoding.base64_decode_bytes_checked": ([binary(b"")], 0, "!"),
        "encoding.utf8_decode_checked": ([binary(b"")], 0, "!"),
        "http.url_decode_checked": ([binary(b"%21")], 1, "!!"),
        "string.substring_checked": (["x", 0, 0], 0, "!"),
        "collections.scale_checked": ([[2], -3], 1, "33-6"),
        "collections.filter_range_checked": ([[2, 1], 0, 1], 1, "331"),
        "json.parse_checked": (["null"], 1, "2"),
        "json.parse_string_checked": (['"x"'], 1, "!x"),
        "json.compact_checked": ([" { } "], 2, "!{}"),
        "json.member_checked": (['{"key":0}', "key"], 1, "!0"),
        "json.element_checked": (["[0]", 0], 1, "!0"),
        "io.read_at": ([0, 2], 2, "!hi"),
    }
    for symbol, (example, count, output) in cases.items():
        node = call("query", id=ids[symbol], fields=["payload"])["payload"]
        iface = node["interface"]
        args = iface["params"][:-1]
        kind = iface["params"][-1]["mut"]
        dest = ["ref", "dest"]
        invoke = ["call", ids[symbol], *(["arg", i] for i in range(len(args))), ["local", 0]]
        first = 33
        emit = ["emit_bytes", ["borrow", dest]]
        if kind == {"vector": "i64"}:
            emit = ["each", ["borrow", dest], 0, ["call", ids["string.emit_i64"], ["local", 1]]]
        elif symbol == "json.parse_checked":
            token = {"kind": "null", "start": 0, "end": 4, "depth": 0}
            first = ["literal", kind["vector"], token]
            emit = ["call", ids["string.emit_i64"], ["length", ["borrow", dest]]]
        body = [
            "block",
            ["bind", "dest", ["alloc", kind, 1]],
            ["do", ["mut", dest, ["push", ["local", 0], first]]],
            ["bind", "answer", ["mut", dest, invoke]],
            ["do", emit],
            ["return", ["ref", "answer"]],
        ]
        payload = {"interface": {"params": args, "result": iface["result"]}, "body": body}
        name = "observe_" + symbol.split(".")[1]
        changes.append(
            {
                "op": "graph.create",
                "args": {"id": "$" + name, "kind": "function", "name": name, "payload": payload},
            }
        )
        options = {}
        if symbol == "io.read_at":
            assert node["inline"]
            caps = node["capabilities"]
            options["replay"] = tape(caps, ([0, 2], {"ok": [104, 105]}))
        changes.append(
            {
                "op": "graph.add_test",
                "args": {
                    "subject": "$" + name,
                    "args": example,
                    "expected": {"ok": count},
                    "expected_output": output,
                    **options,
                },
            }
        )
    tx = call("begin")["tx"]
    refs = call("batch", tx=tx, changes=changes)["refs"]
    probes = {symbol: refs["observe_" + symbol.split(".")[1]] for symbol in cases}
    report = call("commit", tx=tx)
    assert report["ok"], report
    return probes, caps


def data_bytes(value):
    return value.encode() if isinstance(value, str) else bytes.fromhex(value["hex"])


def check_rows(call, probes, symbol, cases):
    run = call("execute", id=probes[symbol], inputs=[args for args, _, _ in cases])
    for case, actual, output in zip(cases, run["results"], run["outputs"], strict=True):
        args, expected, data = case
        if "next" in output:
            output = call("output", digest=output["digest"])
        assert actual == expected, (symbol, args, expected, actual)
        assert data_bytes(output["data"]) == data, (symbol, args, data, output)
    return run["memory"]


def decoders(call, ids, probes):
    cases = {"hex": [], "base64": [], "utf8": []}

    def observe(encoding, args, expected, data=b""):
        cases[encoding].append(([args], expected, b"!" + data))

    rng = random.Random(45103)
    for n in [0, 1, 2, 3, 5, 31, 32, 63, 128, 257]:
        data = rng.randbytes(n)
        observe("hex", data.hex().upper(), {"ok": n}, data)
        observe("base64", base64.b64encode(data).decode(), {"ok": n}, data)
    for text in (
        "",
        "a\0",
        "é🦊",
        "\u007f\u0080\u07ff\u0800\ud7ff\ue000\uffff\U00010000\U0010ffff",
    ):
        observe("utf8", binary(text.encode()), {"ok": len(text)}, text.encode())
    for malformed in (
        "80",
        "ff",
        "c0af",
        "c1bf",
        "e09f80",
        "eda080",
        "f08fbfbf",
        "f4908080",
        "f5808080",
        "f090",
        "c2",
        "e282",
        "e28261",
        "61e282ac80",
    ):
        observe("utf8", {"hex": malformed}, {"error": "invalid_utf8"})
    for text, error in (("x", "odd_length"), ("0Ｆ", "invalid_digit"), ("00aG", "invalid_digit")):
        observe("hex", text, {"error": error})
    for text, error in (
        ("A==", "invalid_length"),
        ("AAAAZm9=", "invalid_padding"),
        ("AA=A", "invalid_padding"),
        ("====", "invalid_padding"),
        ("Zg=A", "invalid_padding"),
        ("AA!A", "invalid_digit"),
    ):
        observe("base64", text, {"error": error})
    for name, examples in cases.items():
        check_rows(call, probes, "encoding." + name + "_decode_checked", examples)
    rows = [([binary(args[0].encode("ascii"))], result, output) for args, result, output in cases["base64"]]
    check_rows(call, probes, "encoding.base64_decode_bytes_checked", rows)
    raw = [b"", b"f", b"fo", b"foo", bytes(range(256))]
    encoded = [base64.b64encode(data) for data in raw]
    for name, src, want in (("encode", raw, encoded), ("decode", encoded, raw)):
        reply = call("execute", id=ids[f"encoding.base64_{name}_bytes"],
                     inputs=[[binary(data)] for data in src])
        assert reply["results"] == [binary(data) for data in want]
    for name, argument in (("hex", "616263"), ("base64", "YWJj"), ("utf8", binary(b"abc"))):
        key = probes["encoding." + name + "_decode_checked"]
        good = call("execute", id=key, args=[argument])
        assert good["result"] == {"ok": 3} and data_bytes(good["output"]["data"]) == b"!abc"
        observed = call(
            "execute", id=key, args=[argument], memory_bytes=good["memory"]["peak_bytes"] - 1
        )
        assert observed["result"] == {"error": "insufficient_memory"}
        assert data_bytes(observed["output"]["data"]) == b"!"


def destinations(call, probes):
    def success(args, text):
        return args, {"ok": len(text)}, ("!" + text).encode()

    def failure(args, reason="invalid_syntax"):
        return args, {"error": reason}, b"!"

    check_rows(
        call,
        probes,
        "http.url_decode_checked",
        [
            ([binary(b"%00%ff+%25")], {"ok": 4}, b"!\0\xff+%"),
            failure([binary(b"good%xx")], "invalid_escape"),
            failure([binary(b"x%a")], "invalid_escape"),
        ],
    )
    check_rows(
        call,
        probes,
        "string.substring_checked",
        [
            success(["🦊 e", 0, 1], "🦊"),
            success(["abc", 3, 0], ""),
            failure(["abc", 3, 1], "invalid_range"),
            failure(["abc", MIN, MAX], "invalid_range"),
        ],
    )
    check_rows(
        call,
        probes,
        "collections.scale_checked",
        [
            ([[3, -2, 0], -2], {"ok": 3}, b"33-640"),
            ([[1, MAX], 2], {"error": "overflow"}, b"33"),
            ([[MIN], -1], {"error": "overflow"}, b"33"),
        ],
    )
    check_rows(
        call,
        probes,
        "collections.filter_range_checked",
        [
            ([[3, -2, 0], -2, 1], {"ok": 2}, b"33-20"),
            ([[1], 2, 1], {"error": "invalid_interval"}, b"33"),
        ],
    )

    valid = [
        ("null", 1),
        ('"🦊"', 1),
        ("-0.01e+20000", 1),
        (' [false, {"k": true}] ', 9),
        ("[" * 256 + "]" * 256, 512),
        (r'"a\uD83E\uDD8A\t\\\""', 1),
    ]
    broken = [
        "",
        "   ",
        "t",
        "truee",
        "false null",
        "01",
        "-01",
        "00.1",
        "2e",
        "1e+",
        "+1",
        ".",
        "1.",
        "0x1",
        "nan",
        "-",
        "}",
        "{]",
        "{}{}",
        "[,0]",
        "[0,]",
        '["key":0]',
        '{"x" 2}',
        '{"x":}',
        '{"x": [],}',
        "{1:2}",
        "[[0]",
        "[ ] 1",
        '"unclosed',
        '"\\',
        '"\n"',
        '"\0"',
        r'"\x00"',
        r'"\uD800"',
        r'"\uDC00"',
        r'"\uD800\u1234"',
        r'"\uD800x\uDC00"',
        r'"\u000x"',
        r'"\uD83E\uDD8A\uDC00"',
    ]
    rows = [([value], {"ok": n}, str(n + 1).encode()) for value, n in valid]
    rows.extend(([value], {"error": "invalid_syntax"}, b"1") for value in broken)
    rows.append((["[" * 257 + "]" * 257], {"error": "too_deep"}, b"1"))
    memory = check_rows(call, probes, "json.parse_checked", rows)
    # Force a failure after at least one valid token. The destination
    # already contains a token, observable even if the last append fails.
    low = call(
        "execute",
        id=probes["json.parse_checked"],
        args=rows[3][0],
        memory_bytes=memory[3]["peak_bytes"] - 1,
    )
    assert (
        low["result"] == {"error": "insufficient_memory"}
        and data_bytes(low["output"]["data"]) == b"1"
    ), low

    strings = ["", "hi", "é🦊", '\b\f\n\r\t\\"/\0', "\U0010ffff"]
    check_rows(
        call,
        probes,
        "json.parse_string_checked",
        [
            *(
                success([json.dumps(text, ensure_ascii=escaped)], text)
                for text in strings
                for escaped in (True, False)
            ),
            *(failure([value]) for value in broken if value.startswith('"')),
            failure(["true"]),
            failure([""]),
            failure(['"x" "y"']),
        ],
    )
    check_rows(
        call,
        probes,
        "json.compact_checked",
        [
            success([' { "x" : [ 1, "a b" ] } '], '{"x":[1,"a b"]}'),
            failure(['{"k":true,}']),
        ],
    )
    check_rows(
        call,
        probes,
        "json.member_checked",
        [
            success([r'{"\u03b1": {"x": 1}, "α": 2}', "α"], '{"x": 1}'),
            success(['{"":null}', ""], "null"),
            failure(['{"nested":{"key":1}}', "key"], "not_found"),
            failure(['{"key":1,}', "key"]),
            failure(["[]", "key"], "wrong_kind"),
        ],
    )
    check_rows(
        call,
        probes,
        "json.element_checked",
        [
            success([' [ [], ["x", 3], 4 ]', 1], '["x", 3]'),
            success(["[false, null]", 1], "null"),
            failure(["[0]", -1], "not_found"),
            failure(["[]", 0], "not_found"),
            failure(["{}", 0], "wrong_kind"),
            failure(["[null,]", 0]),
        ],
    )


def files(call, ids, probes, caps):
    key = probes["io.read_at"]
    first = ([0, 32], {"ok": list(range(32))})
    cases = (
        ([0, 0], (), {"ok": 0}, b""),
        ([-1, 10], (), {"error": "invalid_range"}, b""),
        ([MAX, 1], (), {"error": "invalid_range"}, b""),
        ([0, 8193], (), {"error": "invalid_range"}, b""),
        ([0, 70], (([0, 32], {"ok": []}),), {"ok": 0}, b""),
        ([0, 70], (first, ([32, 32], {"ok": [32]})), {"ok": 33}, bytes(range(33))),
        ([0, 70], (first, ([32, 32], {"error": "io_failure"})), {"error": "io_failure"}, b""),
        ([0, 33], (first, ([32, 1], {"ok": [32, 33]})), {"error": "invalid_reply"}, b""),
    )
    for args, replies, expected, data in cases:
        checked = call("execute", id=key, args=args, replay=tape(caps, *replies))
        assert checked["result"] == expected, checked
        assert data_bytes(checked["output"]["data"]) == b"!" + data
        assert checked["stats"]["external_replayed"] == len(replies)
        assert not checked["stats"]["external_calls"]
        if data:
            low = call(
                "execute",
                id=key,
                args=args,
                replay=tape(caps, *replies),
                memory_bytes=checked["memory"]["peak_bytes"] - 1,
            )
            assert low["result"] == {"error": "insufficient_memory"}, low
            assert data_bytes(low["output"]["data"]) == b"!"
            assert low["stats"]["external_replayed"] == len(replies)
    node = call("query", id=ids["io.write_at"], fields=["payload"])["payload"]
    assert node["inline"]
    for reply, error in ((-1, "invalid_reply"), (33, "invalid_reply"), (31, "short_write")):
        request = ([1, list(range(32))], {"ok": reply})
        checked = call(
            "execute",
            id=ids["io.write_at"],
            args=[1, binary(bytes(range(34)))],
            replay=tape(node["capabilities"], request),
        )
        assert checked["result"] == {"error": error} and checked["stats"]["external_replayed"] == 1
    clock = call("query", id=ids["time.now_unix_ns"], fields=["payload"])["payload"]
    assert clock["inline"]
    for reply in ({"ok": 0}, {"ok": -1}, {"error": "clock_unavailable"}):
        checked = call(
            "execute",
            id=ids["time.now_unix_ns"],
            args=[],
            replay=tape(clock["capabilities"], ([], reply)),
        )
        assert checked["result"] == reply


def live_providers(cli, ids, probes):
    root, db = cli.root, cli.db
    source, target = root / "input.bin", root / "output.bin"
    data = bytes(range(65))
    source.write_bytes(data)
    target.write_bytes(b"")
    grants = root / "grants.json"
    grants.write_bytes(
        subprocess.check_output(
            [
                sys.executable,
                EXAMPLES / "provider.py",
                "--read",
                source,
                "--write",
                target,
                "--clock",
            ]
        )
    )
    read = ["run", db, "--root", probes["io.read_at"]]
    cli.command(*read, "--", "0", "96", error="capability_denied")
    config = ["--capabilities", grants]
    record = root / "read.json"
    observed = cli.command(*read, *config, "--record", record, "--", "0", "96")
    assert observed["result"] == {"ok": 65} and observed["stats"]["external_calls"] == 3
    assert data_bytes(observed["output"]["data"]) == b"!" + data
    source.unlink()
    failed = cli.command(*read, *config, "--", "0", "96")
    assert failed["result"] == {"error": "not_found"} and failed["stats"]["external_calls"] == 1
    assert data_bytes(failed["output"]["data"]) == b"!"
    for flags in ([], ["--no-cache"]):
        replay = cli.command(*read, "--replay", record, *flags, "--", "0", "96")
        assert replay["result"] == observed["result"] and replay["output"] == observed["output"]
        assert replay["stats"]["external_calls"] == 0 and replay["stats"]["external_replayed"] == 3
    write = ["run", db, "--root", ids["io.write_at"], *config, "--"]
    value = json.dumps(binary(data))
    invalid = cli.command(*write, "1", value)
    assert invalid["result"] == {"error": "invalid_range"} and target.read_bytes() == b""
    written = cli.command(*write, "0", value)
    assert written["result"] == {"ok": 65} and target.read_bytes() == data
    clock = cli.command("run", db, "--root", ids["time.now_unix_ns"], *config)
    assert clock["result"]["ok"] > 0 and clock["stats"]["external_calls"] == 1


def exercise(cli, mcp, jobs):
    with Client(
        mcp,
        cli.db,
        "--allow-spec-changes",
        "--policy",
        "tested",
        "--structured-only",
        "--jobs",
        jobs,
    ) as agent:
        call = agent.call
        ids = exported(call)
        reject_unhandled(call, ids)
        arithmetic_and_search(call, ids)
        probes, caps = install_observers(call, ids)
        decoders(call, ids, probes)
        destinations(call, probes)
        files(call, ids, probes, caps)
        planned = checked_composition(call)
        replay = call("stdlib.compose", request={"resolution": planned["resolution"]})
        assert replay["entry"] == planned["entry"] and replay["replayed"]
    live_providers(cli, ids, probes)
    warm = cli.command("verify", cli.db, "--policy", "tested", "--jobs", jobs)
    fresh = cli.command("verify", cli.db, "--policy", "tested", "--jobs", jobs, "--no-cache")
    assert warm["ok"] and fresh["ok"] and warm["snapshot"] == fresh["snapshot"]
    assert warm["checked"] == fresh["checked"] and warm["obligations"] == fresh["obligations"]
    assert warm["stats"]["test_executions"] == warm["stats"]["solver_checks"] == 0
    assert fresh["stats"]["query_reused"] == 0 and fresh["stats"]["test_executions"] > 0
    assert fresh["stats"]["solver_checks"] > 0 and fresh["stats"]["external_replayed"] > 0
    assert fresh["stats"]["external_calls"] == 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--jobs", default="2")
    args = parser.parse_args()
    tools = args.bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        cli = CLI(tools / "graphc", Path(work))
        boot = cli.command("init", work, "--jobs", args.jobs)
        cli.db = Path(boot["database"])
        example = cli.command(
            "apply",
            cli.db,
            "--policy",
            "tested",
            "--allow-spec-changes",
            "--jobs",
            args.jobs,
            data=(EXAMPLES / "checked_hex_v3.json").read_bytes(),
        )
        assert example["ok"] and example["stats"]["test_executions"] == 4, example
        exercise(cli, tools / "graph-mcp", args.jobs)
        print(
            "Checked library errors, propagation, composition, live provider I/O and replay passed"
        )


if __name__ == "__main__":
    main()
