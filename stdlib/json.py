"""A flat, lossless token representation for arbitrary nested JSON documents."""

from .graph import (
    BOOL,
    I64,
    STRINGS,
    TEXT,
    Package,
    Result,
    a,
    add,
    append_validated,
    at,
    b,
    between,
    both,
    build,
    c,
    call,
    case,
    choose,
    copy,
    each,
    either,
    eq,
    exclusive,
    field,
    fold,
    guard,
    length,
    let,
    mul,
    mut,
    require_success,
    result,
    seq,
    sub,
    try_alloc,
    view,
)
from .json_lines import add_lines, unescape

PUNCT = {
    "[": "array_open",
    "]": "array_close",
    "{": "object_open",
    "}": "object_close",
    ":": "colon",
    ",": "comma",
}
KIND = {"enum": ["null", "true", "false", "number", "string", *PUNCT.values()]}
TOKENS = {"vector": {"record": {"kind": KIND, "start": I64, "end": I64, "depth": I64}}}
DOCUMENT = {"record": {"source": TEXT, "tokens": TOKENS}}
USER = {"record": {"id": I64, "name": TEXT}}
MODES = {"vector": BOOL}
STATE = {"record": {"depth": I64, "expect": I64}}
MAX_DEPTH = 256


def kind(label):
    return ["literal", KIND, label]


def token(label, start, end):
    return ["record", {"kind": label, "start": start, "end": end, "depth": 0}]


def span(source, start, end):
    return ["slice", source, start, sub(end, start)]


def one_of(value, *values):
    return either(*(eq(value, allowed) for allowed in values))


def is_whitespace(ch):
    return one_of(ch, 9, 10, 13, 32)


def number(*, checked=False):
    # Syntax only. Keep the original token even for very large exponents.
    start, sign, zero, integer, dot, fraction, power, exponent_sign, exponent = range(9)
    invalid = 9

    def require(predicate, value):
        return choose(predicate, value, invalid) if checked else guard(predicate, value)

    def advance(mode, ch, _):
        digit = choose(
            one_of(mode, start, sign),
            choose(eq(ch, 48), zero, integer),
            choose(
                eq(mode, integer),
                integer,
                choose(
                    one_of(mode, dot, fraction),
                    fraction,
                    require(one_of(mode, power, exponent_sign, exponent), exponent),
                ),
            ),
        )
        prefix = choose(
            both(eq(mode, start), eq(ch, 45)),
            sign,
            require(both(eq(mode, power), one_of(ch, 43, 45)), exponent_sign),
        )
        decimal = require(one_of(mode, integer, zero), dot)
        exp = require(one_of(mode, integer, zero, fraction), power)
        return choose(
            between(ch, 48, 57),
            digit,
            choose(eq(ch, 46), decimal, choose(one_of(ch, 69, 101), exp, prefix)),
        )

    def finish(final):
        valid = one_of(final, zero, integer, fraction, exponent)
        return valid if checked else guard(valid, kind("number"))

    return let(each(a, start, advance), finish)


def atom():
    body = number()
    for word in ("true", "false", "null"):
        matches = both(*(eq(at(a, i), ord(ch)) for i, ch in enumerate(word)))
        literal = guard(eq(length(a), len(word)), guard(matches, kind(word)))
        body = choose(eq(at(a, 0), ord(word[0])), literal, body)
    return body


ATOM = Result(KIND, {"enum": ["invalid_syntax"]})
PARSED = Result(I64, {"enum": ["invalid_syntax", "too_deep", "insufficient_memory"]})
DECODED = Result(I64, {"enum": ["invalid_syntax", "insufficient_memory"]})
SELECTED = Result(I64, {"enum": [*PARSED.error["enum"], "not_found", "wrong_kind"]})


def forward_error(value, source, target):
    """Translate a known enum into a wider result after checking its tag."""
    first, *rest = source.error["enum"]
    error = target.fail(first)
    for label in rest:
        error = choose(
            eq(["unwrap_error", value], ["literal", source.error, label]),
            target.fail(label),
            error,
        )
    return error


def checked_tokens(target, success):
    def scan(items):
        return let(
            mut(items, lambda out: call("std.json.scan", a, out)),
            lambda count: choose(
                ["is_ok", count],
                success(items, count),
                count if target == PARSED else forward_error(count, PARSED, target),
            ),
        )

    return try_alloc(["alloc", TOKENS, 0], scan, target.fail("insufficient_memory"))


def checked_atom():
    body = ATOM.check(number(checked=True), kind("number"), "invalid_syntax")
    for word in ("true", "false", "null"):
        matches = both(*(eq(at(a, i), ord(ch)) for i, ch in enumerate(word)))
        body = choose(choose(eq(length(a), len(word)), matches, False), ATOM.ok(kind(word)), body)
    return body


def valid_contents():
    """Validate a JSON string without allocating a decoded copy."""
    plain, slash, digits, low_slash, low_u, low_digits, invalid = range(7)

    def cursor(mode=plain, left=0, code=0):
        return ["record", {"mode": mode, "left": left, "code": code}]

    def step(s, ch, _):
        mode, left = field(s, "mode"), field(s, "left")
        fail = cursor(invalid)

        def finish(code):
            low = between(code, 0xDC00, 0xDFFF)
            unit = choose(between(code, 0xD800, 0xDBFF), cursor(low_slash), cursor())
            complete = choose(
                eq(mode, low_digits), choose(low, cursor(), fail), choose(low, fail, unit)
            )
            return choose(["gt", left, 1], cursor(mode, sub(left, 1), code), complete)

        def accept(digit):
            code = add(mul(field(s, "code"), 16), ["unwrap", digit])
            return choose(["is_ok", digit], let(code, finish), fail)

        literal = choose(
            eq(ch, 92), cursor(slash), choose(both(["ge", ch, 32], ["ne", ch, 34]), s, fail)
        )
        escaped = choose(
            eq(ch, 117),
            cursor(digits, 4),
            choose(one_of(ch, *map(ord, '"\\/bfnrt')), cursor(), fail),
        )
        return choose(
            eq(mode, plain),
            literal,
            choose(
                eq(mode, slash),
                escaped,
                choose(
                    eq(mode, low_slash),
                    choose(eq(ch, 92), cursor(low_u), fail),
                    choose(
                        eq(mode, low_u),
                        choose(eq(ch, 117), cursor(low_digits, 4), fail),
                        choose(
                            eq(mode, invalid), s, let(call("std.encoding.hex_value", ch), accept)
                        ),
                    ),
                ),
            ),
        )

    return eq(each(a, cursor(), step), cursor())


def checked_lex():
    # Private scratch storage is discarded on any error, including a rejected
    # token after an otherwise well-formed prefix.
    outside, word, quoted, slash, invalid, no_room = range(6)

    def cursor(mode=outside, start=0):
        return ["record", {"mode": mode, "start": start}]

    def push(label, start, end):
        return choose(["try_push", b, token(label, start, end)], cursor(), cursor(no_room))

    def finish(s, end):
        start = field(s, "start")
        word_token = let(
            call("std.json.atom", span(a, start, end)),
            lambda tag: choose(["is_ok", tag], push(["unwrap", tag], start, end), cursor(invalid)),
        )
        return choose(eq(field(s, "mode"), word), word_token, s)

    def step(s, ch, i):
        mode, start, end = field(s, "mode"), field(s, "start"), add(i, 1)
        close = choose(
            call("std.json.valid_contents", span(a, add(start, 1), i)),
            push(kind("string"), start, end),
            cursor(invalid),
        )
        inside = choose(
            eq(mode, slash),
            cursor(quoted, start),
            choose(eq(ch, 92), cursor(slash, start), choose(eq(ch, 34), close, s)),
        )
        space = is_whitespace(ch)
        boundary = either(space, eq(ch, 34), one_of(ch, *map(ord, PUNCT)))
        label = kind("comma")
        for mark, name in PUNCT.items():
            label = choose(eq(ch, ord(mark)), kind(name), label)
        new = choose(space, cursor(), choose(eq(ch, 34), cursor(quoted, i), push(label, i, end)))
        advance = let(
            finish(s, i), lambda last: choose(eq(field(last, "mode"), outside), new, last)
        )
        return choose(
            ["ge", mode, invalid],
            s,
            choose(
                one_of(mode, quoted, slash),
                inside,
                choose(boundary, advance, choose(eq(mode, word), s, cursor(word, i))),
            ),
        )

    def result(s):
        mode = field(s, "mode")
        return choose(
            eq(mode, no_room),
            PARSED.fail("insufficient_memory"),
            PARSED.check(eq(mode, outside), length(b), "invalid_syntax"),
        )

    return let(each(a, cursor(), step), lambda s: let(finish(s, length(a)), result))


def lex():
    outside, word, quoted, slash = range(4)

    def state(mode=outside, start=0, escaped=False):
        return ["record", {"mode": mode, "start": start, "escaped": escaped}]

    def fill(items):
        def finish(s, end):
            start = field(s, "start")
            label = call("std.json.atom", span(a, start, end))
            return choose(eq(field(s, "mode"), word), ["push", items, token(label, start, end)], 0)

        def step(s, ch, i):
            mode, start, escaped = field(s, "mode"), field(s, "start"), field(s, "escaped")
            end = add(i, 1)
            # Escaped strings share the strict surrogate-pair decoder with
            # the streaming reader. A plain string never needs a second copy.
            contents = copy(TEXT, span(a, add(start, 1), i))
            check = let(call("std.json.unescape", contents), lambda decoded: ["drop", decoded])
            close = seq(
                choose(escaped, check, 0),
                ["push", items, token(kind("string"), start, end)],
                state(),
            )
            inside = guard(
                ["ge", ch, 32],
                choose(
                    eq(mode, slash),
                    state(quoted, start, True),
                    choose(eq(ch, 92), state(slash, start, True), choose(eq(ch, 34), close, s)),
                ),
            )
            space = is_whitespace(ch)
            boundary = either(space, eq(ch, 34), one_of(ch, *map(ord, PUNCT)))
            label = kind("comma")
            for mark, name in PUNCT.items():
                label = choose(eq(ch, ord(mark)), kind(name), label)
            punct = seq(["push", items, token(label, i, end)], state())
            next_token = seq(
                finish(s, i), choose(space, state(), choose(eq(ch, 34), state(quoted, i), punct))
            )
            return choose(
                one_of(mode, quoted, slash),
                inside,
                choose(boundary, next_token, choose(eq(mode, word), s, state(word, i))),
            )

        return let(
            each(a, state(), step),
            lambda s: guard(one_of(field(s, "mode"), outside, word), finish(s, length(a))),
        )

    return build(TOKENS, 0, fill)


# The stack stores only the enclosing container kind. A closing delimiter
# completes a value in the parent, so no recursive calls or parent pointers
# are needed. Separate first-item states reject trailing commas.
VALUE, ARRAY_FIRST, OBJECT_FIRST, KEY, COLON, AFTER = range(6)
INVALID, TOO_DEEP = 6, 7


def state(depth, expect):
    return ["record", {"depth": depth, "expect": expect}]


def transition(*, checked=False):
    stack, previous, label = a, b, c
    depth, want = field(previous, "depth"), field(previous, "expect")
    top = sub(depth, 1)
    parent_object = at(stack, top)
    obj = eq(label, kind("object_open"))

    def require(predicate, value, failure=INVALID):
        return (
            choose(predicate, value, state(depth, failure)) if checked else guard(predicate, value)
        )

    enter = require(
        ["lt", depth, MAX_DEPTH],
        seq(
            choose(eq(depth, length(stack)), ["push", stack, obj], ["put", stack, depth, obj]),
            state(add(depth, 1), choose(obj, OBJECT_FIRST, ARRAY_FIRST)),
        ),
        TOO_DEEP,
    )
    close_object = eq(label, kind("object_close"))
    empty = choose(close_object, eq(want, OBJECT_FIRST), eq(want, ARRAY_FIRST))
    leave = require(
        ["gt", depth, 0],
        require(
            both(eq(parent_object, close_object), either(empty, eq(want, AFTER))), state(top, AFTER)
        ),
    )
    comma = require(
        both(eq(want, AFTER), ["gt", depth, 0]), state(depth, choose(parent_object, KEY, VALUE))
    )
    colon = require(eq(want, COLON), state(depth, VALUE))
    key = require(eq(label, kind("string")), state(depth, COLON))
    value = require(
        one_of(want, VALUE, ARRAY_FIRST),
        choose(either(obj, eq(label, kind("array_open"))), enter, state(depth, AFTER)),
    )
    return choose(
        one_of(label, kind("object_close"), kind("array_close")),
        leave,
        choose(
            eq(label, kind("comma")),
            comma,
            choose(
                eq(label, kind("colon")), colon, choose(one_of(want, KEY, OBJECT_FIRST), key, value)
            ),
        ),
    )


def parse(*, checked=False):
    def annotate(items, stack):
        def step(previous, i):
            def check(item):
                label = field(item, "kind")
                closing = one_of(label, kind("array_close"), kind("object_close"))
                return let(
                    call("std.json.transition", stack, previous, label),
                    lambda current: seq(
                        [
                            "put",
                            items,
                            i,
                            [
                                "with",
                                item,
                                "depth",
                                choose(closing, field(current, "depth"), field(previous, "depth")),
                            ],
                        ],
                        current,
                    ),
                )

            advance = let(at(items, i), check)
            if checked:
                return choose(["ge", field(previous, "expect"), INVALID], previous, advance)
            return advance

        final = fold(length(items), state(0, VALUE), step)
        if checked:
            return let(
                final,
                lambda s: choose(
                    eq(field(s, "expect"), TOO_DEEP),
                    PARSED.fail("too_deep"),
                    PARSED.check(eq(s, state(0, AFTER)), length(items), "invalid_syntax"),
                ),
            )
        return guard(eq(final, state(0, AFTER)))

    if checked:
        # A stack entry is required at most once per token, up to MAX_DEPTH.
        capacity = choose(["lt", length(b), MAX_DEPTH], length(b), MAX_DEPTH)
        return let(
            call("std.json.lex", a, b),
            lambda scanned: choose(
                ["is_ok", scanned],
                try_alloc(
                    ["alloc", MODES, capacity],
                    lambda stack: mut(stack, lambda s: annotate(b, s)),
                    PARSED.fail("insufficient_memory"),
                ),
                scanned,
            ),
        )

    return let(
        call("std.json.lex", a),
        lambda items: seq(
            let(
                ["alloc", MODES, 0],
                lambda stack: mut(stack, lambda s: mut(items, lambda t: annotate(t, s))),
            ),
            ["move", items],
        ),
    )


def checked_parser(p):
    text = view(TEXT)
    for helper in ("atom", "lex", "transition"):
        del p.functions[helper]
    p.memory(
        "atom",
        [text],
        ATOM.type,
        checked_atom(),
        "Validate a number, boolean or null token.",
        case(["-7.9E-22"], {"ok": "number"}),
        case(["false"], {"ok": "false"}),
        case(["01"], {"error": "invalid_syntax"}),
        public=False,
    )
    p.memory(
        "valid_contents",
        [text],
        BOOL,
        valid_contents(),
        "Check JSON string contents including paired UTF-16 surrogate escapes.",
        case([r"\uD83E\uDD8A"], True),
        case([r"\uD83E\u0000"], False),
        case([r"\uDD8A"], False),
        case([r"\x00"], False),
        public=False,
    )
    p.memory(
        "lex",
        [text, exclusive(TOKENS)],
        PARSED.type,
        checked_lex(),
        "Read JSON tokens into private scratch storage.",
        case(['["🍊", true]', []], {"ok": 5}),
        case(['[true, "unfinished', []], {"error": "invalid_syntax"}),
        public=False,
    )
    p.memory(
        "transition",
        [exclusive(MODES), STATE, KIND],
        STATE,
        transition(checked=True),
        "Advance the grammar state. Failures are terminal states.",
        case(
            [[], {"depth": 0, "expect": VALUE}, "object_open"], {"depth": 1, "expect": OBJECT_FIRST}
        ),
        case([[], {"depth": 0, "expect": VALUE}, "comma"], {"depth": 0, "expect": INVALID}),
        public=False,
    )
    p.memory(
        "scan",
        [text, exclusive(TOKENS)],
        PARSED.type,
        parse(checked=True),
        "Validate a document into empty private token storage.",
        case(["[{}, 0]", []], {"ok": 6}),
        case(["[true,]", []], {"error": "invalid_syntax"}),
        public=False,
    )

    def publish(items, count):
        return choose(["try_extend", b, items], count, PARSED.fail("insufficient_memory"))

    p.memory(
        "parse_checked",
        [text, exclusive(TOKENS)],
        PARSED.type,
        checked_tokens(PARSED, publish),
        "Append validated token kinds, scalar spans [start,end) and depths. "
        "Return the appended count. Leave output intact on failure.",
        case(['["🍊", true]', []], {"ok": 5}),
        case(["null", []], {"ok": 1}),
        case(["[[]}", []], {"error": "invalid_syntax"}),
        case(["[0,]", []], {"error": "invalid_syntax"}),
        case(["[" * 257 + "]" * 257, []], {"error": "too_deep"}),
    )
    p.reimplement(
        "parse", build(TOKENS, 0, lambda out: require_success(call("std.json.scan", a, out)))
    )

    def decode(start):
        # A decoded string has at most as many scalars as its wire representation.
        return choose(
            ["try_reserve", b, add(start, length(a))],
            guard(unescape(checked=True, destination=b), DECODED.ok(sub(length(b), start))),
            DECODED.fail("insufficient_memory"),
        )

    p.memory(
        "unescape_checked",
        [text, exclusive(TEXT)],
        DECODED.type,
        choose(
            call("std.json.valid_contents", a),
            let(length(b), decode),
            DECODED.fail("invalid_syntax"),
        ),
        "Append decoded JSON string contents without outer quotes. Leave output intact on failure.",
        case([r"\uD83E\uDD8A", "!"], {"ok": 1}),
        case([r"\uD83E", ""], {"error": "invalid_syntax"}),
        case(["", "a"], {"ok": 0}),
    )
    quoted = both(eq(at(a, 0), 34), eq(at(a, sub(length(a), 1)), 34))
    p.memory(
        "parse_string_checked",
        [text, exclusive(TEXT)],
        DECODED.type,
        choose(
            choose(["ge", length(a), 2], quoted, False),
            call("std.json.unescape_checked", span(a, 1, sub(length(a), 1)), b),
            DECODED.fail("invalid_syntax"),
        ),
        "Append the contents of a quoted JSON string. Leave output intact on failure.",
        case([r'"a\tb"', ""], {"ok": 3}),
        case(['""', "x"], {"ok": 0}),
        case(['"foo', ""], {"error": "invalid_syntax"}),
        case(['"a\nb"', ""], {"error": "invalid_syntax"}),
    )
    p.memory(
        "compact_checked",
        [text, exclusive(TEXT)],
        PARSED.type,
        compact(checked=True),
        "Append compact JSON preserving lexemes. Leave output intact on failure.",
        case(["  [ {}, 0 ] ", ""], {"ok": 6}),
        case(["  [ {}, ] ", "x"], {"error": "invalid_syntax"}),
    )
    p.memory(
        "member_checked",
        [text, text, exclusive(TEXT)],
        SELECTED.type,
        select(True, checked=True),
        "Append the first matching JSON object member value. Leave output intact on failure.",
        case([r'{"\u03b1": {"x": 1}, "α": 2}', "α", ""], {"ok": 8}),
        case(['{"x":0}', "a", ""], {"error": "not_found"}),
        case(["[]", "a", ""], {"error": "wrong_kind"}),
        case(["{", "a", ""], {"error": "invalid_syntax"}),
    )
    p.memory(
        "element_checked",
        [text, I64, exclusive(TEXT)],
        SELECTED.type,
        select(False, checked=True),
        "Append a JSON element by zero-based index. Leave output intact on failure.",
        case([' [ [], ["x", 3], 4 ]', 1, ""], {"ok": 8}),
        case(["[]", 0, ""], {"error": "not_found"}),
        case(["[1]", -1, ""], {"error": "not_found"}),
        case(["{}", 0, ""], {"error": "wrong_kind"}),
    )


def compact(nested=False, *, checked=False):
    def fill(items, out):
        def append(_, item, i):
            part = ["extend", out, span(a, field(item, "start"), field(item, "end"))]
            if not nested:
                return part
            # A fragment will acquire one more enclosing array or object.
            opening = one_of(field(item, "kind"), kind("array_open"), kind("object_open"))
            return guard(
                either(["not", opening], ["lt", field(item, "depth"), MAX_DEPTH - 1]), part
            )

        return each(items, 0, append)

    if checked:

        def append(items, count):
            size = each(items, 0, lambda n, t, _: add(n, sub(field(t, "end"), field(t, "start"))))
            return append_validated(PARSED, b, size, fill(items, b))

        return checked_tokens(PARSED, append)
    return let(
        call("std.json.parse", a),
        lambda items: build(TEXT, length(a), lambda out: fill(items, out)),
    )


def quote():
    def fill(out):
        def put(ch):
            return ["push", out, ch]

        def digit(n):
            return put(add(n, choose(["lt", n, 10], 48, 87)))

        def step(_, ch, i):
            control = seq(
                put(92), put(117), put(48), put(48), digit(["div", ch, 16]), digit(["rem", ch, 16])
            )
            return choose(
                ["lt", ch, 32], control, choose(one_of(ch, 34, 92), seq(put(92), put(ch)), put(ch))
            )

        return seq(put(34), each(a, 0, step), put(34))

    return build(TEXT, add(length(a), 2), fill)


def select(object_map, *, checked=False):
    """Select a complete top-level value using the parser's validated token spans."""

    def find_member(items):
        def step(found, item, i):
            # Only a colon at depth one can follow a top-level object key.
            candidate = both(
                eq(found, -1), eq(field(item, "depth"), 1), eq(field(item, "kind"), kind("colon"))
            )

            def match(key):
                quoted = span(a, field(key, "start"), field(key, "end"))
                if checked:

                    def compare(decoded):
                        same = call("std.string.equal", ["borrow", decoded], b)
                        return let(
                            mut(
                                decoded,
                                lambda out: call("std.json.parse_string_checked", quoted, out),
                            ),
                            lambda count: choose(
                                ["is_ok", count],
                                SELECTED.check(same, add(i, 1), "not_found"),
                                forward_error(count, DECODED, SELECTED),
                            ),
                        )

                    return try_alloc(
                        ["alloc", TEXT, 0], compare, SELECTED.fail("insufficient_memory")
                    )
                return let(
                    call("std.json.parse_string", quoted),
                    lambda decoded: choose(
                        call("std.string.equal", ["borrow", decoded], b), add(i, 1), -1
                    ),
                )

            if checked:
                # Only continue on not_found. An allocation failure while
                # decoding a key must never masquerade as an absent member.
                candidate = both(
                    eq(["unwrap_error", found], ["literal", SELECTED.error, "not_found"]),
                    eq(field(item, "depth"), 1),
                    eq(field(item, "kind"), kind("colon")),
                )
                return choose(
                    ["is_ok", found],
                    found,
                    choose(candidate, let(at(items, sub(i, 1)), match), found),
                )
            return choose(candidate, let(at(items, sub(i, 1)), match), found)

        return each(items, SELECTED.fail("not_found") if checked else -1, step)

    def find_element(items):
        # Count the commas that belong to this array. The token following
        # the matching comma starts the value, including any nested container.
        def step(s, item, i):
            comma = both(eq(field(item, "depth"), 1), eq(field(item, "kind"), kind("comma")))
            count, index = field(s, "count"), field(s, "index")
            return choose(
                comma, position(add(count, 1), choose(eq(add(count, 1), b), add(i, 1), index)), s
            )

        def position(count, index):
            return ["record", {"count": count, "index": index}]

        first = choose(both(eq(b, 0), ["gt", length(items), 2]), 1, -1)
        index = field(each(items, position(0, first), step), "index")
        if checked:
            return let(index, lambda i: SELECTED.check(["ge", i, 0], i, "not_found"))
        return index

    def extract(items, index):
        def end(previous, item, i):
            # The next top-level comma or the root close ends this value.
            delimiter = either(
                eq(field(item, "depth"), 0),
                both(eq(field(item, "depth"), 1), eq(field(item, "kind"), kind("comma"))),
            )
            return choose(
                both(eq(previous, -1), ["gt", i, index], delimiter),
                field(at(items, sub(i, 1)), "end"),
                previous,
            )

        start = field(at(items, index), "start")
        value = span(a, start, each(items, -1, end))
        if checked:
            return let(
                value,
                lambda text: SELECTED.check(
                    ["try_extend", c, text], length(text), "insufficient_memory"
                ),
            )
        return guard(["ge", index, 0], copy(TEXT, value))

    find = find_member if object_map else find_element
    expected = kind("object_open" if object_map else "array_open")
    if checked:

        def append(items, count):
            return choose(
                eq(field(at(items, 0), "kind"), expected),
                let(
                    find(items),
                    lambda found: choose(
                        ["is_ok", found], extract(items, ["unwrap", found]), found
                    ),
                ),
                SELECTED.fail("wrong_kind"),
            )

        return checked_tokens(SELECTED, append)
    return let(
        call("std.json.parse", a),
        lambda items: guard(
            eq(field(at(items, 0), "kind"), expected),
            let(find(items), lambda index: extract(items, index)),
        ),
    )


def serialize(object_map, fragments=False):
    def fill(out):
        def append(value, fragment=False):
            convert = "std.json.fragment" if fragment else "std.json.quote"
            return let(call(convert, value), lambda text: ["extend", out, text])

        def step(_, item, i):
            content = (
                seq(
                    append(field(item, "key")),
                    ["push", out, 58],
                    append(field(item, "value"), fragments),
                )
                if object_map
                else append(item, fragments)
            )
            return seq(choose(eq(i, 0), 0, ["push", out, 44]), content)

        return seq(
            ["push", out, 123 if object_map else 91],
            each(a, 0, step),
            ["push", out, 125 if object_map else 93],
        )

    return build(TEXT, 0, fill)


def validate_user(checked_integer=False):
    """Validate a closed object schema. The document may come from an untrusted caller."""
    source, items = field(a, "source"), field(a, "tokens")

    def part(i):
        item = at(items, i)
        return span(source, field(item, "start"), field(item, "end"))

    def matches(key, word):
        return choose(
            eq(length(key), len(word)),
            both(*(eq(at(key, i), ord(ch)) for i, ch in enumerate(word))),
            False,
        )

    def record(number, name):
        identifier = call("std.json.parse_i64", part(number))
        return [
            "record",
            {
                "id": require_success(identifier) if checked_integer else identifier,
                "name": call("std.json.parse_string", part(name)),
            },
        ]

    def keys(first, second):
        return choose(
            matches(first, "id"),
            guard(matches(second, "name"), record(3, 7)),
            guard(both(matches(first, "name"), matches(second, "id")), record(7, 3)),
        )

    # Avoid trusting caller-supplied spans, depth or token kinds. A pair
    # of scalar fields uses exactly nine tokens in either order.
    return let(
        call("std.json.parse", source),
        lambda checked: guard(
            both(eq(length(items), 9), eq(length(checked), 9)),
            guard(
                both(
                    eq(field(at(checked, 0), "kind"), kind("object_open")),
                    each(items, True, lambda ok, token, i: both(ok, eq(token, at(checked, i)))),
                    eq(field(at(items, 4), "kind"), kind("comma")),
                ),
                let(
                    call("std.json.parse_string", part(1)),
                    lambda first: let(
                        call("std.json.parse_string", part(5)), lambda second: keys(first, second)
                    ),
                ),
            ),
        ),
    )


def json_package():
    p = Package("json", dependencies=["collections", "encoding", "string"])
    add_lines(p)
    text = view(TEXT)
    p.add(
        "is_whitespace",
        [I64],
        BOOL,
        is_whitespace(a),
        "Recognize the four JSON whitespace scalars outside a token.",
        case([9], True),
        case([12], False),
        case([160], False),
        ensures=eq(result, either(between(a, 9, 10), eq(a, 13), eq(a, 32))),
    )
    p.memory(
        "atom",
        [text],
        KIND,
        atom(),
        "Validate a number, boolean or null token.",
        case(["-7.9E-22"], "number"),
        case(["false"], "false"),
        public=False,
    )
    tokens = [
        {"kind": "array_open", "start": 0, "end": 1, "depth": 0},
        {"kind": "string", "start": 1, "end": 4, "depth": 1},
        {"kind": "comma", "start": 4, "end": 5, "depth": 1},
        {"kind": "true", "start": 6, "end": 10, "depth": 1},
        {"kind": "array_close", "start": 10, "end": 11, "depth": 0},
    ]
    doc = '["🍊", true]'
    p.memory(
        "lex",
        [text],
        TOKENS,
        lex(),
        "Tokenize JSON and validate escape sequences.",
        case([doc], [item | {"depth": 0} for item in tokens]),
        public=False,
    )
    p.memory(
        "transition",
        [exclusive(MODES), STATE, KIND],
        STATE,
        transition(),
        "Validate the next token against the enclosing array or object.",
        case(
            [[], {"depth": 0, "expect": VALUE}, "object_open"], {"depth": 1, "expect": OBJECT_FIRST}
        ),
        public=False,
    )
    p.memory(
        "parse",
        [text],
        TOKENS,
        parse(),
        "Validate one JSON value and return token kinds, scalar spans [start,end) and depths.",
        case([doc], tokens),
        case(["null"], [{"kind": "null", "start": 0, "end": 4, "depth": 0}]),
    )
    p.memory(
        "compact",
        [text],
        TEXT,
        compact(),
        "Validate and serialize JSON without inter-token whitespace, preserving lexemes.",
        case(
            [' { "x": [ null, -1.32e+09, "\\uD83E\\uDD8A" ] } '],
            '{"x":[null,-1.32e+09,"\\uD83E\\uDD8A"]}',
        ),
    )
    p.memory(
        "parse_string",
        [text],
        TEXT,
        guard(
            ["ge", length(a), 2],
            guard(
                both(eq(at(a, 0), 34), eq(at(a, sub(length(a), 1)), 34)),
                call("std.json.unescape", copy(TEXT, span(a, 1, sub(length(a), 1)))),
            ),
        ),
        "Decode a quoted JSON string, including UTF-16 surrogate pair escapes.",
        case(['"Hi\\u0000"'], "Hi\0"),
    )
    p.memory(
        "quote",
        [text],
        TEXT,
        quote(),
        "Serialize a Unicode string as a JSON string.",
        case(['a"\0\\\n'], '"a\\"\\u0000\\\\\\u000a"'),
    )
    p.memory(
        "serialize_strings",
        [view(STRINGS)],
        TEXT,
        serialize(False),
        "Serialize a vector of strings as a JSON array.",
        case([["a", '"', "🦊"]], '["a","\\"","🦊"]'),
        case([[]], "[]"),
    )
    p.memory(
        "serialize_object",
        [view({"map": [TEXT, TEXT]})],
        TEXT,
        serialize(True),
        "Serialize a map of strings as a JSON object in iteration order.",
        case([[{"key": "a", "value": "b"}]], '{"a":"b"}'),
        case([[]], "{}"),
    )
    p.memory(
        "fragment",
        [text],
        TEXT,
        compact(nested=True),
        "Validate and compact one value with space for an enclosing container.",
        case(["  [ -3.2e4 ]"], "[-3.2e4]"),
        public=False,
    )
    p.memory(
        "array_from_json",
        [view(STRINGS)],
        TEXT,
        serialize(False, fragments=True),
        "Build an array from individually validated JSON values.",
        case([["null", "  [1, 2]", "true"]], "[null,[1,2],true]"),
    )
    p.memory(
        "object_from_json",
        [view({"map": [TEXT, TEXT]})],
        TEXT,
        serialize(True, fragments=True),
        "Build an object from string keys and individually validated JSON values.",
        case([[{"key": "x", "value": " [ -2, {} ] "}]], '{"x":[-2,{}]}'),
    )
    p.memory(
        "member",
        [text, text],
        TEXT,
        select(True),
        "Copy the value of the first matching decoded key. Reject a missing key.",
        case(['{"\\u03b1": {"x": 1}, "α": 2}', "α"], '{"x": 1}'),
    )
    p.memory(
        "element",
        [text, I64],
        TEXT,
        select(False),
        "Copy the value at a zero-based array index. Reject a missing index.",
        case([' [ [], ["x", 3], 4 ]', 1], '["x", 3]'),
    )
    p.memory(
        "parse_i64",
        [text],
        I64,
        guard(eq(call("std.json.atom", a), kind("number")), call("std.string.parse_i64", a)),
        "Decode a JSON integer token as signed i64.",
        case(["-0"], 0),
        case(["-41"], -41),
    )
    p.memory(
        "parse_bool",
        [text],
        BOOL,
        let(
            call("std.json.atom", a),
            lambda tag: guard(one_of(tag, kind("true"), kind("false")), eq(tag, kind("true"))),
        ),
        "Decode a JSON boolean token.",
        case(["false"], False),
        case(["true"], True),
    )
    p.memory(
        "parse_document",
        [TEXT],
        DOCUMENT,
        let(
            call("std.json.parse", ["borrow", a]),
            lambda items: ["record", {"source": ["move", a], "tokens": ["move", items]}],
        ),
        "Parse JSON into a document with owned source text and validated token spans.",
        case([doc], {"source": doc, "tokens": tokens}),
    )
    sample = '{"id":7,"name":"Ada"}'
    labels = [
        "object_open",
        "string",
        "colon",
        "number",
        "comma",
        "string",
        "colon",
        "string",
        "object_close",
    ]
    offsets = [0, 1, 5, 6, 7, 8, 14, 15, 20, 21]
    example = {
        "source": sample,
        "tokens": [
            {"kind": label, "start": offsets[i], "end": offsets[i + 1], "depth": int(0 < i < 8)}
            for i, label in enumerate(labels)
        ],
    }
    p.memory(
        "validate_user",
        [view(DOCUMENT)],
        USER,
        validate_user(),
        "Validate a closed JSON user schema. Require exactly id (i64) and name (string).",
        case([example], {"id": 7, "name": "Ada"}),
        semantic={"limitations": ["Reject unknown, missing and duplicate keys."]},
    )
    return p
