"""Unicode scalar indexing, substring matching and decimal conversion."""

from .graph import (
    BOOL,
    I64,
    MAX,
    MIN,
    NUMBERS,
    STRINGS,
    TEXT,
    Package,
    a,
    add,
    at,
    b,
    between,
    both,
    build,
    c,
    case,
    choose,
    copy,
    each,
    either,
    eq,
    field,
    fold,
    guard,
    length,
    let,
    mul,
    prop,
    result,
    seq,
    sub,
    view,
)


def equal(x, y):
    return choose(
        eq(length(x), length(y)),
        each(x, True, lambda ok, item, i: both(ok, eq(item, at(y, i)))),
        False,
    )


def find(outcome=None):
    # Knuth-Morris-Pratt. Each transition advances the cursor or strictly
    # decreases the matched prefix. Two passes of n steps suffice for each
    # scan and avoid an unbounded inner loop on repeated characters.
    def state(cursor, matched):
        return ["record", {"cursor": cursor, "matched": matched}]

    def scan(text, table, prefix):
        def step(s, _):
            i, k = field(s, "cursor"), field(s, "matched")

            def advance(n):
                updated = state(add(i, 1), n)
                return seq(["push", table, n], updated) if prefix else updated

            fallback = choose(eq(k, 0), advance(0), state(i, at(table, sub(k, 1))))
            done = either(eq(i, length(text)), eq(k, length(b)))
            return choose(done, s, choose(eq(at(text, i), at(b, k)), advance(add(k, 1)), fallback))

        first = fold(length(text), state(int(prefix), 0), step)
        return fold(length(text), first, step)

    prefix = build(NUMBERS, length(b), lambda table: seq(["push", table, 0], scan(b, table, True)))
    absent = outcome.fail("not_found") if outcome else -1

    def found(index):
        return outcome.ok(index) if outcome else index

    match = let(
        prefix,
        lambda table: let(
            scan(a, table, False),
            lambda s: choose(
                eq(field(s, "matched"), length(b)),
                found(sub(field(s, "cursor"), length(b))),
                absent,
            ),
        ),
    )
    return choose(eq(length(b), 0), found(0), choose(["gt", length(b), length(a)], absent, match))


def is_scalar(x):
    return both(between(x, 0, 0x10FFFF), ["not", between(x, 0xD800, 0xDFFF)])


def split():
    def fill(items):
        def part(start, end):
            return ["push", items, copy(TEXT, ["slice", a, start, sub(end, start)])]

        start = each(a, 0, lambda pos, ch, i: choose(eq(ch, b), seq(part(pos, i), add(i, 1)), pos))
        return let(start, lambda pos: part(pos, length(a)))

    return guard(is_scalar(b), build(STRINGS, 0, fill))


def join():
    def fill(out):
        return each(
            a,
            0,
            lambda _, item, i: seq(choose(eq(i, 0), 0, ["extend", out, b]), ["extend", out, item]),
        )

    content = each(a, 0, lambda n, item, _: add(n, length(item)))
    separators = choose(eq(length(a), 0), 0, mul(sub(length(a), 1), length(b)))
    return build(TEXT, add(content, separators), fill)


def whitespace(ch):
    return either(
        between(ch, 9, 13),
        between(ch, 0x2000, 0x200A),
        *(eq(ch, n) for n in (32, 0x85, 0xA0, 0x1680, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000)),
    )


def trim():
    start = each(
        a, 0, lambda first, ch, i: choose(both(eq(first, i), whitespace(ch)), add(i, 1), first)
    )
    return let(
        start,
        lambda first: let(
            each(a, first, lambda last, ch, i: choose(whitespace(ch), last, add(i, 1))),
            lambda end: copy(TEXT, ["slice", a, first, sub(end, first)]),
        ),
    )


def parse_integer(source, start, count, negative):
    # Accumulate nonpositive values. The last allowed digit is 8 only
    # when negative, as the minimum i64 has no positive counterpart.
    floor = -922337203685477580

    def step(total, i):
        digit = sub(at(source, add(start, i)), 48)
        return let(
            digit,
            lambda n: guard(
                both(
                    between(n, 0, 9),
                    either(
                        ["gt", total, floor],
                        both(eq(total, floor), ["le", n, choose(negative, 8, 7)]),
                    ),
                ),
                sub(mul(total, 10), n),
            ),
        )

    return guard(between(count, 1, 19), mul(choose(negative, 1, -1), fold(count, 0, step, 19)))


def decimal(emit=False):
    # Visit divisors in descending order. Work with negative magnitudes so
    # formatting the smallest i64 needs no unsigned cast or allocation trick.
    def write(put):
        def state(divisor, count):
            return ["record", {"divisor": divisor, "count": count}]

        def step(s, _):
            divisor = field(s, "divisor")
            quotient = ["div", a, divisor]
            digit = ["rem", quotient, 10]
            code = choose(["lt", a, 0], sub(48, digit), add(48, digit))
            present = either(eq(divisor, 1), ["ne", quotient, 0])
            return state(
                ["div", divisor, 10],
                choose(present, seq(put(code), add(field(s, "count"), 1)), field(s, "count")),
            )

        sign = choose(["lt", a, 0], seq(put(45), 1), 0)
        return field(fold(19, state(10**18, sign), step, 19), "count")

    if emit:
        return write(lambda ch: ["emit", ch])
    return build(TEXT, 20, lambda out: write(lambda ch: ["push", out, ch]))


def string_package():
    p = Package("string")
    text = view(TEXT)
    p.memory(
        "scalar_count",
        [text],
        I64,
        length(a),
        "Count Unicode scalars, including embedded zeroes and combining marks.",
        case(["🍊a\u0301\0"], 4),
        case([""], 0),
        ensures=both(eq(result, length(a)), ["ge", result, 0]),
        semantic={"properties": ["nonnegative"]},
    )
    p.memory(
        "equal",
        [text, text],
        BOOL,
        equal(a, b),
        "Compare Unicode scalars exactly, including embedded zeroes.",
        case(["á", "a\u0301"], False),
        case(["a\0", "a\0"], True),
    )
    for label, start, expected in (
        ("starts_with", 0, False),
        ("ends_with", sub(length(a), length(b)), True),
    ):
        p.memory(
            label,
            [text, text],
            BOOL,
            choose(
                ["gt", length(b), length(a)],
                False,
                let(["slice", a, start, length(b)], lambda part: equal(part, b)),
            ),
            "Test a scalar " + ("prefix." if label == "starts_with" else "suffix."),
            case(["abc🦊", "c🦊"], expected),
            case(["", ""], True),
        )
    p.memory(
        "find",
        [text, text],
        I64,
        find(),
        "Find a substring in linear time. Return the first scalar offset or -1.",
        case(["🦊aaaaab", "aaab"], 3),
        case(["", ""], 0),
        case(["aba", "bb"], -1),
    )
    p.memory(
        "substring",
        [text, I64, I64],
        TEXT,
        copy(TEXT, ["slice", a, b, c]),
        "Copy a substring by start offset and scalar count.",
        case(["a🦊e", 1, 1], "🦊"),
        requires=both(between(b, 0, length(a)), between(c, 0, sub(length(a), b))),
    )
    p.memory(
        "split",
        [text, I64],
        STRINGS,
        split(),
        "Split on a Unicode scalar, retaining empty fields.",
        case(["🙃α🙃🙃", ord("🙃")], ["", "α", "", ""]),
        case(["", 44], [""]),
        requires=is_scalar(b),
    )
    p.memory(
        "join",
        [view(STRINGS), text],
        TEXT,
        join(),
        "Join strings with a separator between adjacent items.",
        case([["a", "", "x"], "🦊"], "a🦊🦊x"),
        case([[], "x"], ""),
    )
    p.memory(
        "trim",
        [text],
        TEXT,
        trim(),
        "Strip Unicode whitespace at both ends.",
        case(["\t \u3000🦊 x\n\u00a0"], "🦊 x"),
        case(["  "], ""),
    )
    for name, lo, delta in (("lower_ascii", 65, 32), ("upper_ascii", 97, -32)):
        p.memory(
            name,
            [text],
            TEXT,
            build(
                TEXT,
                length(a),
                lambda out, lo=lo, delta=delta: each(
                    a,
                    0,
                    lambda _, ch, i: [
                        "push",
                        out,
                        choose(between(ch, lo, lo + 25), add(ch, delta), ch),
                    ],
                ),
            ),
            "Change ASCII letter case, preserving non-ASCII scalars.",
            case(["AbÇ🦊"], "abÇ🦊" if delta > 0 else "ABÇ🦊"),
            prop(eq(length(result), length(a))),
        )
    p.memory(
        "parse_i64",
        [text],
        I64,
        guard(
            ["gt", length(a), 0],
            let(
                eq(at(a, 0), 45),
                lambda negative: let(
                    choose(negative, 1, 0),
                    lambda start: parse_integer(a, start, sub(length(a), start), negative),
                ),
            ),
        ),
        "Parse an optional minus and 1 to 19 decimal digits with overflow checks.",
        case([str(MIN)], MIN),
        case([str(MAX)], MAX),
        case(["-0"], 0),
    )
    p.memory(
        "format_i64",
        [I64],
        TEXT,
        decimal(),
        "Format a signed decimal integer.",
        case([MIN], str(MIN)),
        case([MAX], str(MAX)),
        case([0], "0"),
        prop(between(length(result), 1, 20)),
    )
    p.add(
        "emit_i64",
        [I64],
        I64,
        decimal(emit=True),
        "Emit signed decimal digits and return the byte count without allocating.",
        case([MIN], 20, output=str(MIN)),
        case([0], 1, output="0"),
        case([100], 3, output="100"),
        effects=["output"],
    )
    return p
