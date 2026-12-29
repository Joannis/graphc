"""Ownership, dynamic collections and recoverable failures across MCP, CLI and C."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client, contract

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
parser.add_argument("--cc", default="/usr/bin/cc")
parser.add_argument("--cxx", default="/usr/bin/c++")
options = parser.parse_args()
tools = options.bin
a, b, c = (["arg", i] for i in range(3))
m, item, index, receiver = (["local", i] for i in range(4))
vector = {"vector": "i64"}
table = {"map": ["i64", "i64"]}
numbers = {"set": "i64"}
word = {"ref": "$word"}
record = {"record": {"label": {"string": 8}, "priority": "i64"}}
mut = {"mut": "bytes"}
view = {"view": "bytes"}
effects = ["memory"]
io = ["input", "memory", "output"]


def function(name, params, result, body, capabilities=effects):
    return {
        "op": "graph.create",
        "args": {
            "id": "$" + name,
            "name": name,
            "kind": "function",
            "payload": {
                "interface": {"params": params, "result": result},
                "effects": capabilities,
                "body": body,
            },
        },
    }


def changed(body):
    return ["let", ["mut", a, body], ["move", a]]


def seed(call):
    count = ["length", a]
    allocation = ["alloc", "bytes", 0]
    append = ["let", ["mut", m, ["push", m, index]], ["move", item]]
    rows = [
        function("owner_read", ["bytes"], "i64", ["add", count, count]),
        function(
            "spare",
            [],
            "i64",
            ["let", ["alloc", "bytes", 19], ["sub", ["capacity", m], ["length", m]]],
        ),
        function(
            "borrowed",
            [view, "i64", "i64"],
            "i64",
            ["length", ["slice", ["slice", a, 0, count], b, c]],
        ),
        function(
            "window", ["i64", "i64"], "i64", ["emit_bytes", ["slice", ["input_view"], a, b]], io
        ),
        function(
            "never_partial",
            ["i64"],
            "i64",
            ["add", ["emit", 65], ["let", ["alloc", "bytes", a], ["memory_used"]]],
            ["memory", "output"],
        ),
        function(
            "staged_output", ["i64"], "i64",
            ["let", ["emit_text", "prefix:"],
             ["let", ["let", ["base64_decode", ["input_view"]], ["emit_bytes", m]],
              ["emit", a]]],
            io,
        ),
        function("append", ["string", {"view": "string"}], "string", changed(["extend", m, b])),
        function(
            "unicode",
            ["string", "i64"],
            "i64",
            ["let", ["mut", a, ["push", m, b]], ["emit_bytes", a]],
            ["memory", "output"],
        ),
        function("read", [{"view": "string"}, "i64"], "i64", ["at", a, b]),
        function(
            "compact_text",
            ["i64", "i64"],
            "string",
            ["let", ["alloc", "string", a],
             ["let", ["mut", m, ["push", m, b]], ["move", item]]],
        ),
        function(
            "try_promote",
            ["i64"],
            "string",
            ["let", ["alloc", "string", a],
             ["let", ["mut", m, ["let", ["push", m, 0],
                                ["if", ["try_push", item, 0x1F98A], 0,
                                 ["put", item, 0, 65]]]], ["move", item]]],
        ),
        function(
            "utf8_input_slice", ["i64", "i64"], "string",
            ["utf8", ["slice", ["input_view"], a, b]], ["input", "memory"],
        ),
        function(
            "edit_utf8_input", ["i64"], "string",
            ["let", ["utf8", ["input_view"]],
             ["let", ["mut", m, ["put", m, 1, a]], ["move", item]]],
            ["input", "memory"],
        ),
        function(
            "check_utf8_before_emit", ["i64"], "i64",
            ["let", ["emit", 33],
             ["let", ["utf8", ["input_view"]], ["emit_bytes", ["slice", m, 0, a]]]],
            io,
        ),
        function(
            "nested_input_text", [], {"record": {"label": "string"}},
            ["record", {"label": ["utf8", ["input_view"]]}], ["input", "memory"],
        ),
        function("replace", ["bytes", "i64", "i64"], "bytes", changed(["put", m, b, c])),
        function("range", ["i64", "i64"], "i64", ["each", ["range", a, b], 0, ["add", m, item]]),
        function("collect", ["i64"], "bytes", ["each", ["range", 0, a], allocation, append]),
        function(
            "cleanup",
            ["i64"],
            "i64",
            ["let", ["fold", 65536, a, allocation, allocation], ["memory_used"]],
        ),
        function(
            "reuse",
            [],
            "i64",
            [
                "let",
                ["alloc", "bytes", 17],
                ["let", ["drop", m], ["try_alloc", ["alloc", "bytes", 17], ["memory_peak"], -1]],
            ],
        ),
        function(
            "reserve",
            ["bytes", "i64"],
            "i64",
            ["mut", a, ["if", ["try_reserve", m, b], ["capacity", m], ["length", m]]],
        ),
        function(
            "clear",
            ["bytes"],
            "i64",
            ["mut", a, ["let", ["clear", m], ["sub", ["capacity", item], ["length", item]]]],
        ),
        function(
            "push",
            ["bytes", "i64"],
            "bytes",
            changed(["if", ["try_push", m, b], 1, ["put", m, 0, 66]]),
        ),
        function(
            "try_extend",
            ["bytes", view],
            "bytes",
            changed(["if", ["try_extend", m, b], 1, ["put", m, 0, 67]]),
        ),
        function(
            "try_insert",
            [table, "i64", "i64"],
            table,
            changed(["if", ["try_insert", m, b, c], True, ["insert", m, 1, 77]]),
        ),
        function(
            "try_alloc",
            ["i64"],
            "i64",
            ["try_alloc", ["alloc", "bytes", a], ["memory_used"], ["memory_limit"]],
        ),
        function(
            "dedup",
            [vector],
            numbers,
            [
                "let",
                ["alloc", numbers, 0],
                [
                    "let",
                    [
                        "mut",
                        m,
                        ["let", ["each", a, False, ["insert", receiver, item]], ["sort", item]],
                    ],
                    ["move", item],
                ],
            ],
        ),
        function(
            "upsert",
            [table, "i64", "i64"],
            table,
            changed(
                [
                    "let",
                    ["insert", m, b, ["add", ["get_or", m, b, 0], c]],
                    ["let", ["remove", item, -1], ["sort", index]],
                ]
            ),
        ),
        function("get", [{"view": table}, "i64"], "i64", ["get", a, b]),
        function(
            "by", [{"vector": record}], {"vector": record}, changed(["sort_by", m, "priority"])
        ),
        function(
            "linked", [], {"vector": word}, ["let", ["alloc", {"vector": word}, 2], ["move", m]]
        ),
        function("mutate", [mut], "i64", ["push", a, 65]),
        function("alias", [mut, mut], "i64", ["add", ["length", a], ["length", b]]),
        function("mixed", [view, mut], "i64", ["add", ["length", a], ["length", b]]),
        function("helper", ["bytes"], "bytes", changed(["call", "$mutate", m])),
        function(
            "protected",
            [mut],
            "i64",
            ["add", ["call", "$mutate", a], ["assert", ["gt", ["length", a], 0], 0]],
        ),
        function(
            "checker", [], "i64", ["try_alloc", ["alloc", "bytes", 0], ["assert", True, 1], 2]
        ),
        function(
            "verify_each", [view], "i64", ["each", a, 0, ["assert", ["ge", item, 0], ["add", m, 1]]]
        ),
        {
            "op": "graph.create",
            "args": {
                "id": "$word",
                "kind": "type",
                "name": "word",
                "payload": {"format": "graphc.type/1", "layout": "u32"},
            },
        },
    ]
    for kind in ("i64", "u64", "i8", "f32", "f64", "bool"):
        t = {"vector": kind}
        rows.append(function("sort_" + kind, [t], t, changed(["sort", m])))
    tx = call("begin")["tx"]
    preview = call("preview", tx=tx, changes=rows)
    ids = preview["refs"]
    call("stage_review", tx=tx, review=preview["review"])
    call("add_test", tx=tx, subject=ids["append"], args=["🦀", "e\u0301"], expected="🦀e\u0301")
    call("add_test", tx=tx, subject=ids["sort_i64"], args=[[2, 3, -7]], expected=[-7, 2, 3])
    call("commit", tx=tx)
    return ids


def invalid(call, ids):
    tx = call("begin")["tx"]
    for reason, params, result, body in [
        ("ownership", ["bytes"], "bytes", a),
        ("ownership", ["bytes"], "i64", ["let", a, 0]),
        ("ownership", ["bytes"], "i64", ["if", True, ["drop", a], 0]),
        ("ownership", ["bytes"], "i64", ["fold", 1, 1, 0, ["drop", a]]),
        ("ownership", ["bytes"], "i64", ["each", ["range", 0, 1], 0, ["drop", a]]),
        ("moved", ["bytes"], "i64", ["let", ["move", a], ["length", a]]),
        ("moved", ["bytes"], "i64", ["let", ["drop", a], ["drop", a]]),
        ("lifetime", ["bytes"], view, ["borrow", a]),
        ("lifetime", [], "i64", ["length", ["alloc", "bytes", 0]]),
        ("lifetime", [mut], "i64", ["let", a, 0]),
        ("borrow", ["bytes"], "i64", ["let", ["borrow", a], ["drop", a]]),
        ("borrow", ["bytes"], "bytes", ["let", ["slice", a, 0, 0], ["move", a]]),
        ("borrow", ["bytes"], "i64", ["mut", a, ["length", a]]),
        ("borrow", ["bytes"], "i64", ["mut", a, ["mut", a, 0]]),
        ("borrow", [mut], "i64", ["let", ["borrow", a], ["push", a, 0]]),
        ("borrow", [mut], "i64", ["each", a, 0, ["push", a, 0]]),
        ("borrow", [mut], "i64", ["extend", a, ["borrow", a]]),
        ("borrow", [mut], "i64", ["call", ids["alias"], a, a]),
        ("borrow", [mut], "i64", ["call", ids["mixed"], ["borrow", a], a]),
        ("type", [view], "i64", ["push", a, 1]),
        ("type", ["bytes"], "bool", ["eq", a, a]),
        ("type", [], "bytes", ["literal", "bytes", 1]),
        ("type", [], {"vector": "bytes"}, 0),
        ("type", [], {"map": ["bytes", "i64"]}, 0),
        ("type", [], {"record": {"v": "bytes"}}, 0),
        ("type", [], {"view": "i64"}, 0),
        ("type", ["bytes"], "i64", ["mut", a, ["push", m, False]]),
        ("type", ["bytes"], "bool", ["contains", a, 1]),
        ("signature", ["range"], "i64", 0),
    ]:
        payload = function("bad", params, result, body)["args"]["payload"]
        failure = call("create", tx=tx, kind="function", payload=payload, error=True)
        assert failure["error"] == reason, (body, failure)
        if reason in ("ownership", "moved", "borrow"):
            assert failure["location"]["field"] == "body"
    for payload in [
        function("bad", ["bytes"], "i64", 0, [])["args"]["payload"],
        function("bad", [], "i64", ["memory_peak"], [])["args"]["payload"],
        function("bad", [], "i64", ["length", ["input_view"]])["args"]["payload"],
        function("bad", [], "i64", ["call", ids["cleanup"], 0], [])["args"]["payload"],
    ]:
        assert (
            call("create", tx=tx, kind="function", payload=payload, error=True)["error"]
            == "effects"
        )
    external = function("bad", [], "i64", 0)["args"]["payload"]
    external["capabilities"] = {"store.put": {"params": ["bytes"], "result": "i64"}}
    assert (
        call("create", tx=tx, kind="function", payload=external, error=True)["error"]
        == "capability"
    )
    assert call("diff", tx=tx)["total"] == 0
    call("abort", tx=tx)


def buffer(data):
    return {"hex": bytes(data).hex()}


def valid(call, ids):
    def execute(name, *args, **options):
        return call("execute", id=ids[name], args=args, **options)

    def value(name, *args, **options):
        return execute(name, *args, **options)["result"]

    def pair(key, value):
        return {"key": key, "value": value}

    tiny = buffer(b"A")
    assert execute("window", 1, 3, input="ABCDE", memory_bytes=0)["memory"] == {
        "budget_bytes": 0,
        "peak_bytes": 0,
        "allocations": 0,
    }
    assert execute("window", 1, 3, input="ABCDE", memory_bytes=0)["output"]["data"] == "BCD"
    size = 1024 * 64
    borrowed = execute("borrowed", buffer(bytes(size)), 17, size - 17, memory_bytes=size + 48)
    assert borrowed["result"] == size - 17 and borrowed["memory"]["allocations"] == 1
    assert borrowed["memory"]["peak_bytes"] == size + 48
    assert value("borrowed", tiny, 1, 0) == 0
    assert value("append", "a\0λ", "🙂e\u0301") == "a\0λ🙂e\u0301"
    assert value("read", "👩‍💻", 1) == 0x200D
    assert value("compact_text", 128, 0, memory_bytes=176) == "\0"
    assert execute("compact_text", 128, 0, memory_bytes=175, error=True)["error"] == "allocation"
    assert value("try_promote", 2, memory_bytes=55) == "A"
    promoted = execute("try_promote", 2, memory_bytes=56)
    assert promoted["result"] == "\0🦊" and promoted["memory"]["peak_bytes"] == 56
    ascii_slice = execute("utf8_input_slice", 1, 4, input="!a\0bc!", memory_bytes=48)
    assert ascii_slice["result"] == "a\0bc" and ascii_slice["memory"]["peak_bytes"] == 48
    assert value("edit_utf8_input", 88, input="abcd", memory_bytes=52) == "aXcd"
    assert execute("edit_utf8_input", 88, input="abcd", memory_bytes=51,
                   error=True)["error"] == "allocation"
    assert value("edit_utf8_input", 0x1F98A, input="abcd", memory_bytes=64) == "a🦊cd"
    assert execute("check_utf8_before_emit", 1, input=buffer(b"A\xff"),
                   error=True)["error"] == "unicode"
    assert value("utf8_input_slice", 1, 7, input="!e\u0301🦊!") == "e\u0301🦊"
    assert value("utf8_input_slice", 0, 0, input="") == ""
    assert execute("utf8_input_slice", 0, 2, input=buffer(b"\xc0\x80"),
                   error=True)["error"] == "unicode"
    text = execute("unicode", "✨\0", 0x10FFFF)
    assert text["output"]["data"] == "✨\0\U0010ffff" and text["result"] == 8
    assert value("replace", tiny, 0, 255) == buffer([255])
    assert value("range", 10, 77) == sum(range(10, 77))
    assert value("collect", 256) == buffer(range(256))
    loop = execute("cleanup", 4096, memory_bytes=96)
    assert loop["result"] == 48 and loop["memory"] == {
        "allocations": 4097,
        "peak_bytes": 96,
        "budget_bytes": 96,
    }
    assert value("reuse", memory_bytes=65) == 65
    assert value("reserve", tiny, 1024, memory_bytes=1072) == 1024
    assert value("reserve", tiny, 1024, memory_bytes=1071) == 1
    assert value("clear", buffer(range(21))) == 21
    assert value("try_alloc", 1, memory_bytes=50) == 49
    assert value("try_alloc", 2**63 - 1, memory_bytes=50) == 50
    assert value("try_alloc", 0, memory_bytes=0) == 0
    assert value("try_alloc", -1, memory_bytes=99) == 99
    assert value("push", tiny, 66, memory_bytes=50) == buffer(b"AB")
    assert value("push", tiny, 66, memory_bytes=49) == buffer(b"B")
    assert value("try_extend", tiny, tiny, memory_bytes=99) == buffer(b"AA")
    assert value("try_extend", tiny, tiny, memory_bytes=98) == buffer(b"C")
    assert value("try_insert", [pair(1, 0)], 2, 1, memory_bytes=96) == [pair(1, 0), pair(2, 1)]
    assert value("try_insert", [pair(1, 0)], 2, 1, memory_bytes=95) == [pair(1, 77)]
    assert value("try_insert", [pair(1, 0)], 1, 2, memory_bytes=72) == [pair(1, 2)]
    assert value("helper", tiny) == buffer(b"AA")
    assert value("linked") == []
    values = [pair(1, 2), pair(-1, 17), pair(-2, 3)]
    assert value("upsert", values, 1, 9) == [pair(-2, 3), pair(1, 11)]
    assert value("get", values, -1) == 17
    rng = random.Random(137)
    integers = [rng.randint(-1000, 1000) for _ in range(10_000)]
    assert value("dedup", integers) == sorted(set(integers))
    assert value("sort_i64", integers) == sorted(integers)
    for name, row in [
        ("bool", [True, False, True, False]),
        ("u64", [2**64 - 1, 2**63, 1, 0]),
        ("i8", [-128, 127, 0, 1, -1]),
        ("f32", [0.5, -1.0, 1.0, 0.0, -0.5]),
        ("f64", [-1.0, 1.0, 0.0, 1.5, -7.0, 1e280]),
    ]:
        assert value("sort_" + name, row) == sorted(row)
    data = [{"label": str(i), "priority": i} for i in [3, -4, 0, 1, -2]]
    assert value("by", data) == sorted(data, key=lambda x: x["priority"])
    batch = call("execute", id=ids["helper"], inputs=[[tiny], [buffer([])]], memory_bytes=50)
    assert batch["results"] == [buffer(b"AA"), tiny]
    assert [r["peak_bytes"] for r in batch["memory"]] == [50, 49]
    failure = call(
        "execute", id=ids["never_partial"], inputs=[[0], [3]], memory_bytes=50, error=True
    )
    assert failure["error"] == "allocation" and failure["case"] == 1 and "outputs" not in failure
    assert "memory" not in failure
    for name, args, reason, site in [
        ("borrowed", [tiny, -1, 0], "bounds", "slice"),
        ("borrowed", [tiny, 1, 2**63 - 1], "bounds", "slice"),
        ("read", ["", 0], "bounds", "at"),
        ("replace", [tiny, 1, 0], "bounds", "put"),
        ("replace", [tiny, 0, -1], "byte_range", "put"),
        ("push", [tiny, 256], "byte_range", "try_push"),
        ("unicode", ["", 0xD800], "unicode", "push"),
        ("get", [values, 0], "missing_key", "get"),
        ("range", [-1, 0], "bounds", "range"),
        ("range", [10, 3], "bounds", "range"),
        ("range", [0, 2**63 - 1], "bounds", "each"),
    ]:
        bad = execute(name, *args, error=True)
        assert bad["error"] == reason and bad["location"]["operation"] == site, bad
        assert (
            bad["location"]["path"]
            == call("expressions", id=ids[name], site=bad["site"], depth=0)["items"][0]["path"]
        )
    for name, args in [
        ("get", [[pair(1, 2), pair(1, 4)], 1]),
        ("replace", [{"hex": "gg"}, 0, 1]),
        ("replace", [{"hex": "a"}, 0, 1]),
        ("sort_i8", [[128]]),
    ]:
        assert execute(name, *args, error=True)["error"] == "type"


def allocation_proof(call, ids):
    tx = call("begin")["tx"]
    source = ids["spare"]
    description = call("describe", topic="memory")
    assert description["descriptor_bytes"] == 48
    expected = description["descriptor_bytes"] + 19
    post = [
        "and",
        ["eq", ["result"], 19],
        ["and", ["eq", ["memory_peak"], expected], ["eq", ["memory_used"], 0]],
    ]

    def claim(minimum):
        law = contract(source, post, pre=["ge", ["memory_limit"], minimum])
        return call("create", tx=tx, kind="contract", payload=law)["id"]

    sufficient = claim(expected)
    proof = call("verify", tx=tx, id=sufficient, verbose=True)
    assert proof["results"][0]["status"] == "proven"
    assert proof["results"][0]["details"]["memory_scope"] == "fresh_arena"
    assert call("verify", tx=tx, id=sufficient)["stats"]["solver_checks"] == 0
    script = call("smt", tx=tx, id=sufficient, part="violation")
    assert script["memory_scope"] == "fresh_arena"
    assert "memory_bytes" in script["text"] and script["stats"]["solver_checks"] == 0
    too_small = claim(expected - 1)
    refuted = call("verify", tx=tx, id=too_small, error=True, verbose=True)
    failure = refuted["results"][0]["details"]["counterexample"]
    assert failure["canonical"] and failure["memory_bytes"] == expected - 1
    replay = call(
        "execute",
        tx=tx,
        id=source,
        args=failure["args"],
        memory_bytes=failure["memory_bytes"],
        error=True,
    )
    assert replay["error"] == failure["reason"] == "allocation"
    assert replay["location"] == failure["location"]
    assert call("execute", tx=tx, id=source, args=[], memory_bytes=expected)["result"] == 19
    call("abort", tx=tx)


def structural(call, ids):
    source = ids["owner_read"]
    tx = call("begin")["tx"]
    revision = call("expressions", id=source, depth=0)["revision"]
    edit = call("extract", tx=tx, id=source, name="read", path="", if_revision=revision)
    assert edit["arguments"] == [["borrow", a]]
    assert edit["interface"]["params"] == [view] and edit["effects"] == effects
    assert call("execute", tx=tx, id=source, args=[buffer(b"abc")])["result"] == 6
    assert call("equivalence", tx=tx, id=source)["status"] == "proven"
    call("abort", tx=tx)

    tx = call("begin")["tx"]

    def extract(node, operation):
        return {"action": "extract", "id": node, "operation": operation, "name": "read"}

    # A full owner can have more capacity than a view exposes. Reject that
    # conversion even when the same owner also occurs as a length operand.
    declined = call(
        "refactor", tx=tx, steps=[extract(ids["spare"], "sub")], preview=False, error=True
    )
    assert declined["error"] == "ownership" and call("diff", tx=tx)["total"] == 0
    change = call(
        "refactor", tx=tx, steps=[extract(source, "length")], preview=False, equivalence=True
    )
    assert change["staged"] and change["equivalence"]["status"] == "proven"
    assert call("execute", tx=tx, id=source, args=[buffer(b"data")])["result"] == 8
    assert call("execute", tx=tx, id=ids["spare"], args=[])["result"] == 19
    call("abort", tx=tx)

    entry = ids["collect"]
    items = call("find", id=entry, operation="each")["items"]
    assert len(items) == 1 and items[0]["path"] == ""
    detail = call("expressions", id=entry, path="/3", verbose=True)
    assert detail["scope"]["locals"] == ["bytes", "i64", "i64"], detail
    assert call("expressions", id=entry, path="/3/1/2", verbose=True)["scope"]["locals"][0] == mut
    assert call("expressions", id=ids["checker"], path="/2", verbose=True)["scope"]["locals"] == [
        "bytes"
    ]
    assert call("expressions", id=ids["checker"], path="/3", verbose=True)["scope"]["locals"] == []
    sort = call("expressions", id=ids["by"], operation="sort_by")["items"][0]
    assert sort["field"] == "priority"
    assert (
        call("expressions", id=ids["by"], path=sort["path"] + "/2", error=True)["error"] == "path"
    )
    info = call("query", id=ids["linked"], fields=["dependencies", "resolved_interface"])
    assert info["resolved_interface"]["result"] == {"vector": "u32"}
    assert info["dependencies"] == [{"kind": "layout", "target": ids["word"]}]
    # A prior write in a sibling expression and the implementation supplying
    # it both influence the assertion. The same holds for each recurrence.
    for name, path, body in [
        ("mutate", "", 0),
        ("protected", "/1", 1),
        ("checker", "/1/2", 10),
        ("verify_each", "/3/2", 0),
    ]:
        tx = call("begin")["tx"]
        node = ids[name]
        revision = call("expressions", id=node, depth=0)["revision"]
        change = {
            "id": node,
            "tx": tx,
            "if_revision": revision,
            "edits": [{"path": path, "body": body}],
        }
        assert call("mutate", **change, error=True)["error"] == "protected"
        call("abort", tx=tx)


def command(db, work):
    # The standalone command validates full JSON arguments before entering
    # generated code and never prints any result descriptor or private handle.
    for name, arguments, expected, bad in [
        ("append", ["ab🙂", "e\u0301"], "ab🙂e\u0301", ['"\\ud800"', '""']),
        ("helper", [{"hex": "00ff"}], {"hex": "00ff41"}, ['{"hex":"a"}']),
        ("sort_i8", [[10, -3, 7]], [-3, 7, 10], ["[128]"]),
        (
            "upsert",
            [[{"key": -1, "value": 3}], 10, 12],
            [{"key": 10, "value": 12}],
            ['[{"key":3,"value":0},{"key":3,"value":5}]', "1", "0"],
        ),
        ("dedup", [[7, 7, -4, 3]], [-4, 3, 7], ["[false]"]),
    ]:
        binary = Path(work) / name
        subprocess.run(
            [tools / "graphc", "build", db, "-O2", "--entry", name, "--exe", binary],
            capture_output=True,
            check=True,
            timeout=60,
        )
        child = subprocess.run(
            [binary, *map(json.dumps, arguments)], capture_output=True, check=True, timeout=10
        )
        assert not child.stderr and json.loads(child.stdout) == expected, (name, child)
        child = subprocess.run([binary, *bad], capture_output=True, check=False, timeout=10)
        assert (
            child.returncode == 1
            and not child.stdout
            and json.loads(child.stderr)["error"] == "argument"
        )


def native_input_text(db, work):
    for name, args, expected in (
        ("utf8_input_slice", ["1", "3"], "abc"),
        ("nested_input_text", [], {"label": "!abc!"}),
    ):
        binary = Path(work) / name
        subprocess.run(
            [tools / "graphc", "build", db, "-O2", "--entry", name, "--exe", binary],
            capture_output=True, check=True, timeout=60,
        )
        child = subprocess.run(
            [binary, *args], input=b"!abc!", capture_output=True, check=True, timeout=10,
        )
        assert json.loads(child.stdout) == expected, child


def native_output_staging(db, work):
    binary = Path(work) / "staged_output"
    subprocess.run(
        [tools / "graphc", "build", db, "-O2", "--entry", "staged_output", "--exe", binary],
        capture_output=True, check=True, timeout=60,
    )
    for incoming, argument, status, expected in (
        (b"AGJj/w==", "33", 0, b"prefix:\0bc\xff!"),
        (b"", "33", 0, b"prefix:!"),
        (b"AGJj/w==", "256", 2, "byte_range"),
        (b"AGJj/w!=", "33", 2, "assertion"),
        (b"A" * (16 * 1024 * 1024 + 1), "33", 1, "limit"),
    ):
        result = subprocess.run([binary, argument], input=incoming, capture_output=True, timeout=10)
        assert result.returncode == status, result
        if status:
            assert not result.stdout and json.loads(result.stderr)["error"] == expected, result
        else:
            assert result.stdout == expected and not result.stderr, result


def native(db, work, ids):
    # Multiple functions use the same descriptor type. A rejected argument
    # belongs to the invoked function, independent of declaration order.
    package = Path(work) / "native"
    subprocess.run(
        [tools / "graphc", "build", db, "-O2", "--library", package],
        capture_output=True,
        check=True,
        timeout=60,
    )
    header, *members = map(json.loads, (package / "manifest.jsonl").read_text().splitlines())
    lookup = {member["id"]: member for member in members}
    alias, mixed, borrowed, verify = (
        lookup[ids[name]] for name in ("alias", "mixed", "borrowed", "verify_each")
    )
    mutable = alias["c_params"][1]
    loan = mixed["c_params"][1]
    (package / "client.cpp").write_text(f"""
#include "graphc.h"
#include <cassert>
#include <string_view>
int main(int argc, char **argv) {{
  uint8_t bytes[128], other[128];
  GCMemory m, second;
  assert(!graphc_init(&m, bytes, sizeof bytes, nullptr, 0, nullptr, 0, nullptr));
  assert(!graphc_init(&second, other, sizeof other, nullptr, 0, nullptr, 0, nullptr));
  const uint8_t initial[] = {{65, 66}};
  {mutable} x, y;
  assert(!{mutable}_init(&m, initial, 2, &x));
  assert(!{mutable}_init(&m, initial, 1, &y));
  {loan} read{{&m, x.ticket, 1, 1}};
  const std::string_view mode = argc > 1 ? argv[1] : "";
  if (mode == "alias") (void){alias["c_function"]}(&m, x, x);
  if (mode == "mixed") (void){mixed["c_function"]}(&m, read, x);
  if (mode == "arena") (void){verify["c_function"]}(&second, read);
  if (mode == "span") {{
    read.count = 2;
    (void){borrowed["c_function"]}(&m, read, 0, 0);
  }}
  if (mode == "input") {{
    {loan} invalid{{&m, UINT64_MAX, 0, 0}};
    (void){loan}_length(invalid);
  }}
  if (mode == "whole") {{
    {loan} invalid{{&m, x.ticket, 0, UINT64_MAX}};
    (void){loan}_at(invalid, 0);
  }}
  assert({alias["c_function"]}(&m, x, y) == 3);
  assert({mixed["c_function"]}(&m, read, y) == 2);
  assert({loan}_length(read) == 1 && {loan}_at(read, 0) == 66);
  assert(!graphc_release(&m, x.ticket));
  if (mode == "stale") (void){verify["c_function"]}(&m, read);
  assert({mutable}_at(y, 0) == 65);
  assert(!graphc_release(&m, y.ticket) && !graphc_used(&m));
}}
""")
    flags = ["-pedantic", "-Wall", "-Wextra", "-Werror", "-O2"]
    for cmd in (
        [options.cc, "-std=c11", *flags, "-c", header["guards"], header["memory_runtime"]],
        [
            options.cxx,
            "-std=c++20",
            *flags,
            "client.cpp",
            "graphc_guards.o",
            "graphc_memory.o",
            header["archive"],
            "-o",
            "client",
        ],
        ["./client"],
    ):
        subprocess.run(cmd, cwd=package, check=True, timeout=60)
    for case, reason, node in (
        ("alias", "invalid_owner", "alias"),
        ("mixed", "invalid_owner", "mixed"),
        ("arena", "invalid_owner", "verify_each"),
        ("input", "invalid_owner", None),
        ("whole", "bounds", None),
        ("span", "bounds", "borrowed"),
        ("stale", "invalid_owner", "verify_each"),
    ):
        job = subprocess.run(
            ["./client", case], cwd=package, capture_output=True, check=False, timeout=10
        )
        assert job.returncode == 2 and not job.stdout, (case, job)
        error = json.loads(job.stderr)
        assert error["error"] == reason and error["site"] == 0, (case, error)
        if node:
            assert error["node"] == ids[node], (case, error, ids[node])


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "memory.sqlite"
    with Client(tools / "graph-mcp", db, "--structured-only", "--timeout-ms", "30000") as agent:
        ids = seed(agent.call)
        invalid(agent.call, ids)
        valid(agent.call, ids)
        allocation_proof(agent.call, ids)
        structural(agent.call, ids)
    command(db, work)
    native_input_text(db, work)
    native_output_staging(db, work)
    native(db, work, ids)
