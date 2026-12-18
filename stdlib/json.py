"""A flat, lossless token representation for arbitrary nested JSON documents."""

from .graph import (
    BOOL,
    I64,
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
    mut,
    result,
    seq,
    sub,
    view,
)
from .json_lines import add_lines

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


def number():
    # Syntax only. Keep the original token even for very large exponents.
    start, sign, zero, integer, dot, fraction, power, exponent_sign, exponent = range(9)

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
                    guard(one_of(mode, power, exponent_sign, exponent), exponent),
                ),
            ),
        )
        prefix = choose(
            both(eq(mode, start), eq(ch, 45)),
            sign,
            guard(both(eq(mode, power), one_of(ch, 43, 45)), exponent_sign),
        )
        decimal = guard(one_of(mode, integer, zero), dot)
        exp = guard(one_of(mode, integer, zero, fraction), power)
        return choose(
            between(ch, 48, 57),
            digit,
            choose(eq(ch, 46), decimal, choose(one_of(ch, 69, 101), exp, prefix)),
        )

    return let(
        each(a, start, advance),
        lambda final: guard(one_of(final, zero, integer, fraction, exponent), kind("number")),
    )


def atom():
    body = number()
    for word in ("true", "false", "null"):
        matches = both(*(eq(at(a, i), ord(ch)) for i, ch in enumerate(word)))
        literal = guard(eq(length(a), len(word)), guard(matches, kind(word)))
        body = choose(eq(at(a, 0), ord(word[0])), literal, body)
    return body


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


def state(depth, expect):
    return ["record", {"depth": depth, "expect": expect}]


def transition():
    stack, previous, label = a, b, c
    depth, want = field(previous, "depth"), field(previous, "expect")
    top = sub(depth, 1)
    parent_object = at(stack, top)
    obj = eq(label, kind("object_open"))
    enter = guard(
        ["lt", depth, MAX_DEPTH],
        seq(
            choose(eq(depth, length(stack)), ["push", stack, obj], ["put", stack, depth, obj]),
            state(add(depth, 1), choose(obj, OBJECT_FIRST, ARRAY_FIRST)),
        ),
    )
    close_object = eq(label, kind("object_close"))
    empty = choose(close_object, eq(want, OBJECT_FIRST), eq(want, ARRAY_FIRST))
    leave = guard(
        ["gt", depth, 0],
        guard(
            both(eq(parent_object, close_object), either(empty, eq(want, AFTER))), state(top, AFTER)
        ),
    )
    comma = guard(
        both(eq(want, AFTER), ["gt", depth, 0]), state(depth, choose(parent_object, KEY, VALUE))
    )
    colon = guard(eq(want, COLON), state(depth, VALUE))
    key = guard(eq(label, kind("string")), state(depth, COLON))
    value = guard(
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


def parse():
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

            return let(at(items, i), check)

        return guard(eq(fold(length(items), state(0, VALUE), step), state(0, AFTER)))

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


def compact(nested=False):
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


def select(object_map):
    """Select a complete top-level value using the parser's validated token spans."""

    def find_member(items):
        def step(found, item, i):
            # Only a colon at depth one can follow a top-level object key.
            candidate = both(
                eq(found, -1), eq(field(item, "depth"), 1), eq(field(item, "kind"), kind("colon"))
            )

            def match(key):
                quoted = span(a, field(key, "start"), field(key, "end"))
                return let(
                    call("std.json.parse_string", quoted),
                    lambda decoded: choose(
                        call("std.string.equal", ["borrow", decoded], b), add(i, 1), -1
                    ),
                )

            return choose(candidate, let(at(items, sub(i, 1)), match), found)

        return each(items, -1, step)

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
        return field(each(items, position(0, first), step), "index")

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
        return guard(["ge", index, 0], copy(TEXT, span(a, start, each(items, -1, end))))

    find = find_member if object_map else find_element
    expected = kind("object_open" if object_map else "array_open")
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


def validate_user():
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
        return [
            "record",
            {
                "id": call("std.json.parse_i64", part(number)),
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
