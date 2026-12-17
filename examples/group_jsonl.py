#!/usr/bin/env python3
"""Emit the original standalone JSON Lines graph, including its recursive writer.

For the versioned client see stdlib/group_jsonl.json. Both graphs share
the same streaming parser. This script preserves the original graph UUIDs.
"""

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from stdlib import json_lines as lines
from stdlib.encoding import hex_value
from stdlib.graph import field

(HEX, ESCAPE, FINISH, UNESCAPE, NUMBER, APPEND, ROW, INGEST, DECIMAL, QUOTE, WRITE, STREAM) = [
    f"6b000000-0000-4000-8000-{i:012d}" for i in range(1, 13)
]
NUMBERS = {"vector": "i64"}
SKIP, KEY_FIRST, VALUE_FIRST = [f"6b000000-0000-4000-8000-{i:012d}" for i in range(13, 16)]
GROUPS = {"map": ["string", NUMBERS]}
MUT = {"mut": GROUPS}
PARSER = {"record": {"code": "i64", "high": "i64", "left": "i64", "slash": "bool"}}
IO = ["input", "memory", "output"]
a, b, c, d, e, f = (["arg", i] for i in range(6))
x, y, z, w = (["local", i] for i in range(4))


def hex_digit():
    return hex_value(folded=True)


def append():
    update = ["mut", ["get", a, b], ["push", x, c]]
    existing = ["let", update, ["drop", b]]
    vector = ["let", ["alloc", NUMBERS, 1], ["let", ["mut", x, ["push", x, c]], ["move", y]]]
    insert = ["assert", ["insert", a, ["move", b], vector], 0]
    return ["if", ["contains", a, b], existing, insert]


def decimal():
    prefix = ["if", ["ge", a, 10], ["call", DECIMAL, ["div", a, 10]], 0]
    return [
        "if",
        ["lt", a, 0],
        [
            "let",
            ["emit", 45],
            [
                "let",
                ["if", ["le", a, -10], ["call", DECIMAL, ["sub", 0, ["div", a, 10]]], 0],
                ["emit", ["sub", 48, ["rem", a, 10]]],
            ],
        ],
        ["let", prefix, ["emit", ["add", 48, ["rem", a, 10]]]],
    ]


def stream():
    # Finish one group per output page. No key is cloned or transferred.
    entry = ["at", a, b]
    sort_one = ["mut", field(entry, "value"), ["sort", x]]
    report = ["call", WRITE, field(entry, "key"), field(entry, "value")]
    more = ["lt", ["add", b, 1], ["length", a]]
    page = ["let", sort_one, ["let", report, more]]
    flush = [
        "let",
        ["if", ["eq", b, 0], ["sort", a], 0],
        ["if", ["lt", b, ["length", a]], page, False],
    ]
    return ["if", c, flush, ["let", ["call", INGEST, a], True]]


# Map the shared parser's calls to the local definitions in this graph.
LOCAL = {
    getattr(lines, name): globals()[name]
    for name in (
        "HEX",
        "ESCAPE",
        "FINISH",
        "UNESCAPE",
        "NUMBER",
        "APPEND",
        "ROW",
        "INGEST",
        "DECIMAL",
        "QUOTE",
        "WRITE",
        "SKIP",
        "KEY_FIRST",
        "VALUE_FIRST",
    )
}


def bind_local(expr):
    if isinstance(expr, list):
        return [bind_local(x) for x in expr]
    if isinstance(expr, dict):
        return {k: bind_local(v) for k, v in expr.items()}
    return LOCAL.get(expr, expr)


def function(uid, name, params, result, body, effects=()):
    return {
        "op": "graph.create",
        "args": {
            "id": uid,
            "name": name,
            "kind": "function",
            "payload": {
                "interface": {"params": params, "result": result},
                "body": bind_local(body),
                "effects": list(effects),
            },
        },
    }


def program():
    memory = ["memory"]
    read = ["input", "memory"]
    output = ["memory", "output"]
    return {
        "changes": [
            function(HEX, "hex_digit", ["i64"], "i64", hex_digit()),
            function(ESCAPE, "escape", ["i64"], "i64", lines.escape()),
            function(
                FINISH,
                "finish_code",
                [{"mut": "string"}, "i64", "i64"],
                PARSER,
                lines.finish_code(),
                memory,
            ),
            function(UNESCAPE, "unescape", ["string"], "string", lines.unescape(), memory),
            function(NUMBER, "number", ["i64", "i64"], "i64", lines.number(), ["input"]),
            function(APPEND, "append", [MUT, "string", "i64"], "i64", append(), memory),
            function(SKIP, "skip", ["i64"] * 3, "i64", lines.skip(), ["input"]),
            function(
                KEY_FIRST,
                "key_first",
                [MUT, "i64", "i64", "i64", "bool"],
                "i64",
                lines.members(True, standalone=True),
                read,
            ),
            function(
                VALUE_FIRST,
                "value_first",
                [MUT, "i64", "i64", "i64", "bool"],
                "i64",
                lines.members(False, standalone=True),
                read,
            ),
            function(
                ROW, "row", [MUT, "i64", "i64", "i64", "bool", "i64"], "i64", lines.row(), read
            ),
            function(INGEST, "ingest", [MUT], "i64", lines.ingest(), read),
            function(DECIMAL, "decimal", ["i64"], "i64", decimal(), ["output"]),
            function(QUOTE, "quote", [{"view": "string"}], "i64", lines.quote(), output),
            function(
                WRITE,
                "write",
                [{"view": "string"}, {"view": NUMBERS}],
                "i64",
                lines.write(),
                output,
            ),
            function(STREAM, "group_jsonl", [MUT, "i64", "bool"], "bool", stream(), IO),
        ]
    }


if __name__ == "__main__":
    print(json.dumps(program()))
