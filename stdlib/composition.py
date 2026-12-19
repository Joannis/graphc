"""Operations with induction proofs and a composable, closed ID document schema."""

from .graph import (
    I64,
    LIMIT,
    NUMBERS,
    TEXT,
    Result,
    a,
    add,
    at,
    b,
    between,
    both,
    c,
    case,
    choose,
    each,
    eq,
    field,
    length,
    mul,
    result,
    sub,
    view,
)

SIZE = 10
WINDOW = {"vector": "u8", "capacity": SIZE}
CHARS = {"string": SIZE}
ROW = {"record": {"id": I64}}
PARSED = {"ok": ROW, "error": I64}


def prefix(p, text):
    # At every checkpoint n is either the first hit or the prefix length.
    def hit(item):
        return ["ge", item, 128] if text else ["lt", item, b]

    def step(n, item, i):
        return choose(both(eq(n, i), ["not", hit(item)]), add(i, 1), n)

    def law(n, seen):
        j = ["proof_index"]
        return both(
            between(n, 0, seen),
            choose(["lt", n, seen], hit(at(a, n)), True),
            choose(both(["ge", j, 0], ["lt", j, n]), ["not", hit(at(a, j))], True),
        )

    p.memory(
        "ascii_prefix" if text else "first_below",
        [view(TEXT)] if text else [view(NUMBERS), I64],
        I64,
        each(a, 0, step),
        "Count the leading ASCII scalars in a Unicode string."
        if text
        else "Locate the first element below a threshold or return the vector length.",
        case(["abéX"] if text else [[7, 6, 3, 5], 5], 2),
        case([""] if text else [[], 0], 0),
        case(["abc"] if text else [[2, 4, 5], 2], 3),
        requires=["le", length(a), LIMIT] if text else True,
        ensures=law(result, length(a)),
        invariant=law(["local", 0], ["local", 1]),
    )


def snapshot(p, *, checked=False):
    size = ["input_length"]
    data = ["vector", "u8", SIZE]
    for i in range(SIZE):
        data.append(["cast", "u8", choose(["lt", i, size], ["byte", i], 0)])
    fits = ["le", size, SIZE]
    contents = ["slice", data, 0, size]
    if checked:
        outcome = Result(WINDOW, I64)
        body = outcome.check(fits, contents, 3)
        p.replace(
            "small_file",
            outcome.type,
            body,
            "Read a complete snapshot of at most ten bytes. Error 3 means oversized input.",
            case([], {"ok": [65, 0, 255]}, input=b"A\0\xff"),
            case([], {"ok": []}, input=b""),
            case([], {"error": 3}, input=b"0123456789A"),
            case([], {"ok": list(b"0123456789")}, input=b"0123456789"),
            ensures=eq(result, body),
        )
        return
    body = choose(fits, contents, ["vector", "u8", SIZE])
    p.add(
        "small_file",
        [],
        WINDOW,
        body,
        "Read a complete input snapshot of at most ten bytes or return an empty vector.",
        case([], [65, 0, 255], input=b"A\0\xff"),
        case([], [], input=b"0123456789A"),
        case([], list(b"0123456789"), input=b"0123456789"),
        effects=["input"],
        ensures=eq(result, body),
    )


def decode(p, *, checked=False):
    chars = ["string", SIZE]
    valid = []
    for i in range(SIZE):
        byte = choose(["lt", i, length(a)], ["cast", I64, at(a, i)], 0)
        valid.append(["le", byte, 127])
        chars.append(byte)
    contents = ["slice", chars, 0, length(a)]
    if checked:
        outcome = Result(CHARS, I64)
        body = outcome.check(both(*valid), contents, 4)
        p.replace(
            "ascii_window",
            outcome.type,
            body,
            "Decode up to ten ASCII bytes. Error 4 means non-ASCII input.",
            case([[97, 98, 99]], {"ok": "abc"}),
            case([[65, 255]], {"error": 4}),
            case([[]], {"ok": ""}),
            case([[0, 127]], {"ok": "\0\x7f"}),
            ensures=eq(result, body),
        )
        return
    body = choose(both(*valid), contents, ["string", SIZE])
    p.add(
        "ascii_window",
        [WINDOW],
        CHARS,
        body,
        "Decode up to ten ASCII bytes or return empty text for a non-ASCII window.",
        case([[97, 98, 99]], "abc"),
        case([[65, 255]], ""),
        case([[]], ""),
        ensures=eq(result, body),
    )


def document(p):
    size = length(a)
    fail = ["error", ROW, 1]
    syntax = [eq(at(a, i), ord(ch)) for i, ch in enumerate('{"id":')]
    syntax.append(eq(at(a, sub(size, 1)), ord("}")))
    syntax.append(choose(["gt", size, 8], ["ne", at(a, 6), 48], True))
    value = 0
    for i in range(6, SIZE - 1):
        active = ["lt", i, sub(size, 1)]
        digit = sub(at(a, i), 48)
        syntax.append(choose(active, between(digit, 0, 9), True))
        value = choose(active, add(mul(value, 10), digit), value)
    parsed = ["ok", I64, ["record", {"id": value}]]
    body = choose(["ge", size, 8], choose(both(*syntax), parsed, fail), fail)
    p.add(
        "parse_id",
        [CHARS],
        PARSED,
        body,
        'Parse exactly {"id":N} with a canonical decimal integer in 0..999. Error 1 is syntax.',
        case(['{"id":0}'], {"ok": {"id": 0}}),
        case(['{"id":999}'], {"ok": {"id": 999}}),
        case(['{"id":02}'], {"error": 1}),
        case(['{"id":-1}'], {"error": 1}),
        case([""], {"error": 1}),
        ensures=eq(result, body),
    )
    valid = between(field(["unwrap", a], "id"), b, c)
    body = choose(["is_ok", a], choose(valid, a, ["error", ROW, 2]), a)
    p.add(
        "validate_id",
        [PARSED, I64, I64],
        PARSED,
        body,
        "Keep parsed IDs within inclusive bounds. Propagate parse errors and return error 2 outside the bounds.",
        case([{"ok": {"id": 7}}, 7, 8], {"ok": {"id": 7}}),
        case([{"ok": {"id": 7}}, 8, 12], {"error": 2}),
        case([{"error": 1}, 0, 1], {"error": 1}),
        ensures=eq(result, body),
    )


def validate_record(p):
    body = choose(between(field(a, "id"), b, c), ["ok", I64, a], ["error", ROW, 2])
    p.add(
        "validate_record",
        [ROW, I64, I64],
        PARSED,
        body,
        "Check an already decoded ID against inclusive bounds. Error 2 means out of range.",
        case([{"id": 7}, 7, 8], {"ok": {"id": 7}}),
        case([{"id": 7}, 8, 12], {"error": 2}),
        case([{"id": 7}, 8, 7], {"error": 2}),
        ensures=eq(result, body),
    )


def verified_operations(p):
    if p.name == "std.io":
        snapshot(p)
    elif p.name == "std.json":
        document(p)
    elif p.name == "std.collections":
        prefix(p, False)
    elif p.name == "std.string":
        prefix(p, True)
        decode(p)
    else:
        return False
    return True
