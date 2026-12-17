#!/usr/bin/env python3
"""Emit a GraphC changeset that groups unsigned key,value CSV rows from stdin.

Each field contains one to nine decimal digits and each row ends in LF.
All parsing, grouping, sorting and formatting run in the compiled graph.
"""

import json

PARSE, GROUP, DECIMAL, SERIALIZE, REPORT = [
    f"6a000000-0000-4000-8000-{i:012d}" for i in range(1, 6)
]
ROWS = {"vector": {"record": {"key": "i64", "value": "i64"}}}
GROUPS = {"map": ["i64", {"record": {"count": "i64", "sum": "i64"}}]}
ARG = ["arg", 0]


def local(index=0):
    return ["local", index]


def field(record, label):
    return ["field", record, label]


def owner(kind, fill):
    # The mutable loan ends before the owner moves to the caller.
    return [
        "let",
        ["alloc", kind, 0],
        ["let", ["mut", local(), fill], ["move", local(1)]],
    ]


def parse():
    # The loop carries a fixed-size parser state. Only complete records enter
    # the runtime-sized vector. Nine digits per field also bounds group sums.
    empty = ["record", {"digits": 0, "key": 0, "number": 0, "second": False}]
    state, byte, rows = local(), local(1), local(3)
    digits = field(state, "digits")
    number = field(state, "number")
    second = field(state, "second")
    comma = [
        "assert",
        ["and", ["not", second], ["gt", digits, 0]],
        ["record", {"digits": 0, "key": number, "number": 0, "second": True}],
    ]
    complete = ["record", {"key": field(state, "key"), "value": number}]
    newline = [
        "assert",
        ["and", second, ["gt", digits, 0]],
        ["let", ["push", rows, complete], empty],
    ]
    digit = ["sub", byte, 48]
    more = [
        "assert",
        ["and", ["lt", digits, 9], ["and", ["ge", digit, 0], ["le", digit, 9]]],
        [
            "with",
            ["with", state, "digits", ["add", digits, 1]],
            "number",
            ["add", ["mul", number, 10], digit],
        ],
    ]
    step = ["if", ["eq", byte, 44], comma, ["if", ["eq", byte, 10], newline, more]]
    done = ["let", ["each", ARG, empty, step], ["assert", ["eq", local(), empty], 0]]
    return owner(ROWS, done)


def group():
    groups, row = local(3), local(1)
    previous = ["get_or", groups, field(row, "key"), ["record", {"count": 0, "sum": 0}]]
    # The let shifts both the map and row by one inside insert.
    updated = [
        "record",
        {
            "count": ["add", field(local(), "count"), 1],
            "sum": ["add", field(local(), "sum"), field(local(2), "value")],
        },
    ]
    step = ["let", previous, ["insert", local(4), field(local(2), "key"), updated]]
    fill = ["let", ["each", ARG, False, step], ["sort", local(1)]]
    return owner(GROUPS, fill)


def decimal():
    value = ["arg", 1]
    prefix = ["if", ["ge", value, 10], ["call", DECIMAL, ARG, ["div", value, 10]], 0]
    return ["let", prefix, ["push", ARG, ["add", 48, ["rem", value, 10]]]]


def serialize():
    output, entry = local(3), local(1)
    summary = field(entry, "value")
    # Array operands are evaluated from left to right. Each operation returns
    # the running buffer length. The array itself is a short inline value.
    write = [
        "array",
        ["call", DECIMAL, output, field(entry, "key")],
        ["push", output, 44],
        ["call", DECIMAL, output, field(summary, "count")],
        ["push", output, 44],
        ["call", DECIMAL, output, field(summary, "sum")],
        ["push", output, 10],
    ]
    return owner("bytes", ["each", ARG, 0, ["length", write]])


def report():
    # The records die as soon as grouping finishes. The map dies before
    # emission. None of the three calls copies the borrowed input.
    rows = ["call", PARSE, ["input_view"]]
    groups = ["let", rows, ["call", GROUP, ["borrow", local()]]]
    encoded = ["let", groups, ["call", SERIALIZE, ["borrow", local()]]]
    return ["let", encoded, ["emit_bytes", local()]]


def function(uid, name, params, result, body, effects=("memory",)):
    return {
        "op": "graph.create",
        "args": {
            "id": uid,
            "kind": "function",
            "name": name,
            "payload": {
                "interface": {"params": params, "result": result},
                "effects": list(effects),
                "body": body,
            },
        },
    }


def program():
    return {
        "changes": [
            function(PARSE, "parse", [{"view": "bytes"}], ROWS, parse()),
            function(GROUP, "group", [{"view": ROWS}], GROUPS, group()),
            function(DECIMAL, "decimal", [{"mut": "bytes"}, "i64"], "i64", decimal()),
            function(SERIALIZE, "serialize", [{"view": GROUPS}], "bytes", serialize()),
            function(REPORT, "report", [], "i64", report(), ("input", "memory", "output")),
        ]
    }


if __name__ == "__main__":
    print(json.dumps(program()))
