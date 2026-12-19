"""Streaming parser and serializer for the key/value JSON Lines schema."""

from .graph import (
    BOOL,
    GROUPS,
    I64,
    NUMBERS,
    TEXT,
    a,
    b,
    between,
    both,
    c,
    case,
    d,
    e,
    exclusive,
    f,
    field,
    seq,
    uid,
    view,
)

MUT = exclusive(GROUPS)
PARSER = {"record": {"code": I64, "high": I64, "left": I64, "slash": BOOL}}
x, y, z, w = (["local", i] for i in range(4))

HEX = uid("std.encoding.hex_value")
APPEND = uid("std.collections.group_push")
DECIMAL = uid("std.string.emit_i64")
ESCAPE = uid("std.json.escape")
FINISH = uid("std.json.finish_code")
UNESCAPE = uid("std.json.unescape")
NUMBER = uid("std.json.number")
SKIP = uid("std.json.skip")
KEY_FIRST = uid("std.json.key_first")
VALUE_FIRST = uid("std.json.value_first")
ROW = uid("std.json.row")
INGEST = uid("std.json.ingest_groups")
QUOTE = uid("std.json.write_content")
WRITE = uid("std.json.write_group")


def actions(*operations):
    # Array elements are evaluated in order. All these operations produce i64.
    return ["length", ["array", *operations]]


def matching(start, text):
    return both(*[["eq", ["byte", ["add", start, i]], ord(ch)] for i, ch in enumerate(text)])


def choices(value, cases, fallback):
    for ch, result in reversed(list(cases.items())):
        fallback = ["if", ["eq", value, ord(ch)], result, fallback]
    return fallback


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


def unescape(checked=False, destination=None):
    # each binds parser state, current scalar and index above the mutable string.
    left = field(x, "left")
    high = field(x, "high")
    out = w if destination is None else destination
    digit = ["call", HEX, y]
    if checked:
        digit = ["let", digit, ["assert", ["is_ok", x], ["unwrap", x]]]
    code = ["add", ["mul", field(x, "code"), 16], digit]
    digits = [
        "if",
        ["eq", left, 1],
        ["call", FINISH, out, high, code],
        state(code, high, ["sub", left, 1]),
    ]
    escaped = [
        "if",
        ["eq", y, 117],
        state(high=high, left=4),
        ["assert", ["eq", high, 0], ["let", ["push", out, ["call", ESCAPE, y]], state()]],
    ]
    normal = [
        "if",
        ["eq", y, 92],
        state(high=high, slash=True),
        [
            "assert",
            both(["eq", high, 0], ["ne", y, 34], ["ge", y, 32]),
            ["let", ["push", out, y], state()],
        ],
    ]
    step = ["if", ["gt", left, 0], digits, ["if", field(x, "slash"), escaped, normal]]
    valid = ["eq", ["each", a, state(), step], state()]
    if destination is not None:
        return valid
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


def members(key_first, *, standalone=False):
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
    raw = ["slice", ["input_view"], y, size]
    decoded = ["utf8", raw] if standalone else ["call", uid("std.encoding.utf8_decode"), raw]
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


def add_lines(p):
    p.add(
        "escape",
        [I64],
        I64,
        escape(),
        "Decode one short JSON escape.",
        case([ord("n")], 10),
        public=False,
    )
    initial = {"code": 0, "high": 0, "left": 0, "slash": False}
    p.memory(
        "finish_code",
        [exclusive(TEXT), I64, I64],
        PARSER,
        finish_code(),
        "Complete one escaped UTF-16 code unit.",
        case(["", 0, 0xD800], initial | {"high": 0xD800}),
        case(["", 0xD800, 0xDC00], initial),
        public=False,
    )
    p.memory(
        "unescape",
        [TEXT],
        TEXT,
        unescape(),
        "Decode the contents of a JSON string without its enclosing quotes.",
        case(["a\\n\\uD83E\\uDD8A"], "a\n🦊"),
        case([""], ""),
    )
    p.add(
        "number",
        [I64, I64],
        I64,
        number(),
        "Read signed decimal bytes from a page.",
        case([0, 3], -12, input="-12"),
        effects=["input"],
        public=False,
    )
    p.add(
        "skip",
        [I64] * 3,
        I64,
        skip(),
        "Skip inter-token space in the current record.",
        case([0, 4, 1], 3, input=" \t x"),
        effects=["input"],
        public=False,
    )
    one = '{"key":"x","value":-4}'
    two = '{"value":-4,"key":"x"}'
    for name, first, text, sep in (("key_first", True, one, 18), ("value_first", False, two, 11)):
        p.memory(
            name,
            [MUT, I64, I64, I64, BOOL],
            I64,
            members(first),
            "Read both members and add one value to the group map.",
            case([[], 1, sep, 20, False], 0, input=text),
            effects=["input"],
            public=False,
        )
    p.memory(
        "row",
        [MUT, I64, I64, I64, BOOL, I64],
        I64,
        row(),
        "Read an object in either field order.",
        case([[], 0, 18, len(one), False, 10], 0, input=one),
        effects=["input"],
        public=False,
    )
    p.memory(
        "ingest_groups",
        [MUT],
        I64,
        ingest(),
        "Group key and i64 value rows from a line-aligned input page. Return zero.",
        case([[]], 0, input=one + "\n" + two),
        case([[]], 0, input='{"key":"\\u03b1","value":0}\n'),
        effects=["input"],
    )
    p.memory(
        "write_content",
        [view(TEXT)],
        I64,
        quote(),
        "Emit escaped string contents.",
        case(["x"], 120, output="x"),
        effects=["output"],
        public=False,
    )
    p.memory(
        "write_group",
        [view(TEXT), view(NUMBERS)],
        BOOL,
        seq(write(), True),
        "Emit one key and values JSON object followed by LF. Preserve value order.",
        case(['a"🦊', [-3, 5]], True, output='{"key":"a\\"🦊","values":[-3,5]}\n'),
        effects=["output"],
    )
