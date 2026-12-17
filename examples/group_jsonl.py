#!/usr/bin/env python3
"""Build a GraphC graph for a JSON Lines stream.

Input rows have the shape {"key":"...","value":-123} in either field order.
Keys are JSON strings, including escaped surrogate pairs. Values are signed i64.
Output is one {"key":"...","values":[...]} line per sorted key.
This script emits only the graph. The isolated worker processes all data.
"""

import json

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


def field(value, key):
    return ["field", value, key]


def both(*conditions):
    if len(conditions) == 1:
        return conditions[0]
    return ["and", conditions[0], both(*conditions[1:])]


def between(n, lo, hi):
    return both(["ge", n, lo], ["le", n, hi])


def actions(*operations):
    # Array elements are evaluated in order. All these operations produce i64.
    return ["length", ["array", *operations]]


def matching(start, text):
    return both(*[["eq", ["byte", ["add", start, i]], ord(ch)] for i, ch in enumerate(text)])


def choices(value, cases, fallback):
    for ch, result in reversed(list(cases.items())):
        fallback = ["if", ["eq", value, ord(ch)], result, fallback]
    return fallback


def hex_digit():
    number = ["sub", a, 48]
    letter = ["bit_or", a, 32]
    return [
        "if",
        between(a, 48, 57),
        number,
        ["assert", between(letter, 97, 102), ["sub", letter, 87]],
    ]


def escape():
    return choices(
        a,
        {ch: ord(ch) for ch in '"\\/'} | dict(zip("bfnrt", [8, 12, 10, 13, 9])),
        ["assert", False, 0],
    )


def state(code=0, high=0, left=0, slash=False):
    return ["record", {"code": code, "high": high, "left": left, "slash": slash}]


def finish_code():
    # c is the completed UTF-16 code unit. Only a high surrogate may
    # survive this step, and it must be followed by an escaped low one.
    pair = ["add", 0x10000, ["add", ["mul", 1024, ["sub", b, 0xD800]], ["sub", c, 0xDC00]]]
    low = ["assert", between(c, 0xDC00, 0xDFFF), ["let", ["push", a, pair], state()]]
    single = ["if", between(c, 0xD800, 0xDBFF), state(high=c), ["let", ["push", a, c], state()]]
    return ["if", ["ne", b, 0], low, single]


def unescape():
    # each binds parser state, current scalar and index above the mutable string.
    left = field(x, "left")
    high = field(x, "high")
    code = ["add", ["mul", field(x, "code"), 16], ["call", HEX, y]]
    digits = [
        "if",
        ["eq", left, 1],
        ["call", FINISH, w, high, code],
        state(code, high, ["sub", left, 1]),
    ]
    escaped = [
        "if",
        ["eq", y, 117],
        state(high=high, left=4),
        ["assert", ["eq", high, 0], ["let", ["push", w, ["call", ESCAPE, y]], state()]],
    ]
    normal = [
        "if",
        ["eq", y, 92],
        state(high=high, slash=True),
        [
            "assert",
            both(["eq", high, 0], ["ne", y, 34], ["ge", y, 32]),
            ["let", ["push", w, y], state()],
        ],
    ]
    step = ["if", ["gt", left, 0], digits, ["if", field(x, "slash"), escaped, normal]]
    valid = ["eq", ["each", a, state(), step], state()]
    return ["let", ["alloc", "string", ["length", a]], ["assert", ["mut", x, valid], ["move", x]]]


def number():
    negative = ["eq", ["byte", a], 45]
    start = ["add", a, ["if", negative, 1, 0]]
    count = ["sub", b, start]
    digit = ["sub", ["byte", ["add", start, y]], 48]
    # Accumulate as a nonpositive integer so the most negative i64 fits.
    # At the last digit, x is the digit and y is the old accumulator.
    floor = -922337203685477580
    fits = ["or", ["gt", y, floor], both(["eq", y, floor], ["le", x, ["if", negative, 8, 7]])]
    step = ["let", digit, ["assert", both(between(x, 0, 9), fits), ["sub", ["mul", y, 10], x]]]
    valid = both(between(count, 1, 19), ["or", ["eq", count, 1], ["ne", ["byte", start], 48]])
    return ["assert", valid, ["mul", ["if", negative, 1, -1], ["fold", 19, count, 0, step]]]


def append():
    update = ["mut", ["get", a, b], ["push", x, c]]
    existing = ["let", update, ["drop", b]]
    vector = ["let", ["alloc", NUMBERS, 1], ["let", ["mut", x, ["push", x, c]], ["move", y]]]
    insert = ["assert", ["insert", a, ["move", b], vector], 0]
    return ["if", ["contains", a, b], existing, insert]


def skip():
    # Walk from a towards b (exclusive) in direction c. A non-space first
    # byte is the common case, so compact input needs no whitespace loop.
    def whitespace(pos):
        return ["let", ["byte", pos], ["or", ["eq", x, 32], ["or", ["eq", x, 9], ["eq", x, 13]]]]

    n = ["mul", ["sub", b, a], c]
    here = ["eq", x, ["add", a, ["mul", y, c]]]
    step = ["if", here, ["if", whitespace(x), ["add", x, c], x], x]
    scan = ["fold", 16777216, n, a, step]
    return ["assert", ["gt", n, 0], ["if", whitespace(a), scan, a]]


def consume(start, bound, direction, *tokens):
    """Emit a sequence of checked token reads, skipping only inter-token space."""
    if not tokens:
        return start
    token = tokens[0]
    index = x if direction == 1 else ["sub", x, len(token) - 1]
    next_pos = ["add", x, len(token) * direction]
    room = ["ge", ["mul", ["sub", bound, x], direction], len(token)]
    rest = consume(next_pos, bound, direction, *tokens[1:])
    return [
        "let",
        ["call", SKIP, start, bound, direction],
        ["assert", room, ["assert", matching(index, token), rest]],
    ]


def members(key_first):
    # b and d bound the contents of the object. If key comes first, its
    # closing quote is found by reading backwards from the last colon.
    # Otherwise read forward from the first comma. Punctuation inside a
    # string never controls where we split the two fields.
    if key_first:
        start = consume(b, c, 1, '"key"', ":", '"')
        end = consume(c, b, -1, ":", '"value"', ",", '"')
        first = ["call", SKIP, ["add", c, 1], ["add", d, 1], 1]
        last = ["call", SKIP, d, c, -1]
    else:
        start = consume(c, d, 1, ",", '"key"', ":", '"')
        end = consume(d, c, -1, '"')
        first = ["call", SKIP, consume(b, c, 1, '"value"', ":"), c, 1]
        last = ["call", SKIP, ["sub", c, 1], b, -1]
    size = ["sub", ["add", x, 1], y]
    decoded = ["utf8", ["slice", ["input_view"], y, size]]
    parsed = ["let", decoded, ["if", e, ["call", UNESCAPE, ["move", x]], ["move", x]]]
    key = ["let", start, ["let", end, ["assert", ["ge", size, 0], parsed]]]
    value = ["call", NUMBER, first, ["add", last, 1]]
    return ["assert", both(["gt", c, b], ["lt", c, d]), ["call", APPEND, a, key, value]]


def row():
    left = consume(b, d, 1, "{")
    right = consume(["sub", d, 1], b, -1, "}")
    first = ["call", SKIP, y, x, 1]
    key_first = ["eq", ["byte", ["add", x, 1]], ord("k")]
    submit = [
        "if",
        key_first,
        ["call", KEY_FIRST, a, x, c, y, e],
        ["call", VALUE_FIRST, a, x, f, y, e],
    ]
    return ["let", left, ["let", right, ["let", first, submit]]]


def ingest():
    def initial(start):
        return ["record", {"begin": start, "colon": 0, "comma": 0, "complex": False, "quotes": 0}]

    def submit(s, end):
        check = ["or", field(s, "complex"), ["ne", field(s, "quotes"), 6]]
        return ["call", ROW, a, field(s, "begin"), field(s, "colon"), end, check, field(s, "comma")]

    # Unescaped strings need no second copy. Inter-token tabs and CR are
    # harmless on the slower path that enforces escapes in the key itself.
    complete = ["let", submit(y, z), initial(["add", w, 1])]
    advance = [
        "record",
        {
            "begin": field(y, "begin"),
            "colon": ["if", ["eq", x, 58], z, field(y, "colon")],
            "comma": [
                "if",
                both(["eq", x, 44], ["eq", field(y, "comma"), 0]),
                z,
                field(y, "comma"),
            ],
            "complex": ["or", field(y, "complex"), ["or", ["eq", x, 92], ["lt", x, 32]]],
            "quotes": ["add", field(y, "quotes"), ["if", ["eq", x, 34], 1, 0]],
        },
    ]
    step = ["let", ["byte", y], ["if", ["eq", x, 10], complete, advance]]
    size = ["input_length"]
    scan = ["fold", 16777216, size, initial(0), step]
    return ["let", scan, ["if", ["lt", field(x, "begin"), size], submit(x, size), 0]]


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


def emit(text):
    return [["emit", ord(ch)] for ch in text]


def quote():
    def digit(value):
        return ["emit", ["add", value, ["if", ["lt", value, 10], 48, 87]]]

    control = actions(*emit("\\u00"), digit(["div", y, 16]), digit(["rem", y, 16]))
    ordinary = ["if", ["lt", y, 128], ["emit", y], ["emit_bytes", ["slice", a, z, 1]]]
    escaped = actions(["emit", 92], ["emit", y])
    step = [
        "if",
        ["lt", y, 32],
        control,
        ["if", ["or", ["eq", y, 34], ["eq", y, 92]], escaped, ordinary],
    ]
    return ["each", a, 0, step]


def write():
    comma = ["if", ["gt", z, 0], ["emit", 44], 0]
    values = ["each", b, 0, actions(comma, ["call", DECIMAL, y])]
    return actions(
        *emit('{"key":"'), ["call", QUOTE, a], *emit('","values":['), values, *emit("]}\n")
    )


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


def function(uid, name, params, result, body, effects=()):
    return {
        "op": "graph.create",
        "args": {
            "id": uid,
            "name": name,
            "kind": "function",
            "payload": {
                "interface": {"params": params, "result": result},
                "body": body,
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
            function(ESCAPE, "escape", ["i64"], "i64", escape()),
            function(
                FINISH,
                "finish_code",
                [{"mut": "string"}, "i64", "i64"],
                PARSER,
                finish_code(),
                memory,
            ),
            function(UNESCAPE, "unescape", ["string"], "string", unescape(), memory),
            function(NUMBER, "number", ["i64", "i64"], "i64", number(), ["input"]),
            function(APPEND, "append", [MUT, "string", "i64"], "i64", append(), memory),
            function(SKIP, "skip", ["i64"] * 3, "i64", skip(), ["input"]),
            function(
                KEY_FIRST,
                "key_first",
                [MUT, "i64", "i64", "i64", "bool"],
                "i64",
                members(True),
                read,
            ),
            function(
                VALUE_FIRST,
                "value_first",
                [MUT, "i64", "i64", "i64", "bool"],
                "i64",
                members(False),
                read,
            ),
            function(ROW, "row", [MUT, "i64", "i64", "i64", "bool", "i64"], "i64", row(), read),
            function(INGEST, "ingest", [MUT], "i64", ingest(), read),
            function(DECIMAL, "decimal", ["i64"], "i64", decimal(), ["output"]),
            function(QUOTE, "quote", [{"view": "string"}], "i64", quote(), output),
            function(
                WRITE, "write", [{"view": "string"}, {"view": NUMBERS}], "i64", write(), output
            ),
            function(STREAM, "group_jsonl", [MUT, "i64", "bool"], "bool", stream(), IO),
        ]
    }


if __name__ == "__main__":
    print(json.dumps(program()))
