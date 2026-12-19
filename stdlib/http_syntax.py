"""GraphC byte grammar shared by HTTP request parsing and response writers."""

from .graph import (
    BOOL,
    BYTES,
    I64,
    a,
    add,
    at,
    between,
    binary,
    both,
    build,
    call,
    case,
    choose,
    each,
    either,
    eq,
    field,
    fold,
    guard,
    length,
    let,
    mul,
    require_success,
    result,
    sub,
    view,
)

DATA = view(BYTES)
MAX_HEAD = 16384
MAX_TARGET = 8192
MAX_BODY = 1024 * 1024
MAX_OVERHEAD = 65536
MAX_FIELDS = 100
NAME = {"string": 40}
METHOD = {"string": 10}
PATH = {"string": 38}
REQUEST = {
    "record": {
        "status": I64,
        "method_end": I64,
        "path_end": I64,
        "target_end": I64,
        "fields_at": I64,
        "body_at": I64,
        "length": I64,
        "chunked": BOOL,
        "head": BOOL,
    }
}
FIELD = {"record": {"colon": I64, "start": I64, "end": I64}}


def http(name, *args):
    return call("std.http." + name, *args)


def request(status, **values):
    return {k: values.get(k, False if t == BOOL else 0) for k, t in REQUEST["record"].items()} | {
        "status": status
    }


def record(**fields):
    return ["record", fields]


def update(value, **changes):
    for name, replacement in changes.items():
        value = ["with", value, name, replacement]
    return value


def when(*branches, default):
    for predicate, value in reversed(branches):
        default = choose(predicate, value, default)
    return default


def one_of(value, values):
    return either(*(eq(value, ch) for ch in values))


def span(data, start, end):
    return ["slice", data, start, sub(end, start)]


def lower(ch):
    return choose(between(ch, 65, 90), add(ch, 32), ch)


def matches(data, literal, *, insensitive=False):
    """Match the entire span. Always check its size before accessing bytes."""

    def byte_at(i):
        ch = at(data, i)
        return lower(ch) if insensitive else ch

    return choose(
        eq(length(data), len(literal)),
        both(*(eq(byte_at(i), ord(ch)) for i, ch in enumerate(literal))),
        False,
    )


def same(data, text, *, insensitive=False):
    def compare(acc, i):
        x, y = at(data, i), at(text, i)
        return both(acc, eq(lower(x), lower(y)) if insensitive else eq(x, y))

    return choose(eq(length(data), length(text)), fold(length(text), True, compare, 63), False)


def digit(ch):
    return between(ch, 48, 57)


def alpha(ch):
    return between(["bit_or", ch, 32], 97, 122)


def token(ch):
    return either(digit(ch), alpha(ch), one_of(ch, b"!#$%&'*+-.^_" + bytes([96]) + b"|~"))


def whitespace(ch):
    return either(eq(ch, 32), eq(ch, 9))


def field_byte(ch):
    return either(eq(ch, 9), between(ch, 32, 126), between(ch, 128, 255))


def parse_field():
    """Split at the first colon and trim SP/HTAB without decoding the field value."""

    def position(colon, start, end):
        return record(colon=colon, start=start, end=end)

    def step(state, ch, i):
        colon = field(state, "colon")
        start = field(state, "start")
        end = field(state, "end")
        invalid = position(-2, 0, 0)
        after = add(i, 1)
        name = choose(
            both(eq(ch, 58), ["gt", i, 0]),
            position(i, after, after),
            choose(http("token_byte", ch), state, invalid),
        )
        blank = choose(eq(start, end), position(colon, after, after), state)
        return when(
            (eq(colon, -2), state),
            (eq(colon, -1), name),
            (whitespace(ch), blank),
            (field_byte(ch), position(colon, start, after)),
            default=invalid,
        )

    return each(a, position(-1, 0, 0), step)


def valid_percent(checked=False):
    # The countdown forbids both an invalid digit and a trailing short escape.
    def step(left, ch, _):
        digit = http("hex_digit", ch)
        digit_ok = ["is_ok", digit] if checked else ["ge", digit, 0]
        return choose(
            eq(left, 0),
            choose(eq(ch, 37), 2, 0),
            choose(both(["gt", left, 0], digit_ok), sub(left, 1), -1),
        )

    return eq(each(a, 0, step), 0)


def url_decode(checked=False, destination=None):
    def fill(out):
        def step(skip, ch, i):
            def escaped():
                high = http("hex_digit", at(a, add(i, 1)))
                low = http("hex_digit", at(a, add(i, 2)))
                if checked:
                    high, low = require_success(high), require_success(low)
                return add(mul(high, 16), low)

            # Expressions in the two inactive iterations never read ahead.
            return choose(
                eq(skip, 0),
                let(
                    ["push", out, choose(eq(ch, 37), escaped(), ch)],
                    lambda _: choose(eq(ch, 37), 2, 0),
                ),
                sub(skip, 1),
            )

        return each(a, 0, step)

    if destination is not None:
        return fill(destination)
    return guard(http("valid_percent", a), build(BYTES, length(a), fill))


def syntax(package):
    package.add(
        "token_byte",
        [I64],
        BOOL,
        token(a),
        "Recognize an HTTP token byte in a method or field name.",
        case([65], True),
        case([58], False),
        case([0], False),
        ensures=choose(result, between(a, 33, 126), True),
    )
    package.add(
        "hex_digit",
        [I64],
        I64,
        choose(digit(a), sub(a, 48), choose(between(lower(a), 97, 102), sub(lower(a), 87), -1)),
        "Decode an ASCII hex digit or return -1 for any other word.",
        case([48], 0),
        case([65], 10),
        case([102], 15),
        case([71], -1),
        ensures=both(
            between(result, -1, 15),
            eq(["ge", result, 0], either(digit(a), between(a, 65, 70), between(a, 97, 102))),
        ),
    )
    package.memory(
        "valid_percent",
        [DATA],
        BOOL,
        valid_percent(),
        "Check percent escapes before URL decoding.",
        case([binary("a%2f+%00")], True),
        case([binary("a%2")], False),
        case([binary("%z1")], False),
    )
    package.memory(
        "url_decode",
        [DATA],
        BYTES,
        url_decode(),
        "Percent-decode a URI component once to bytes. Preserve plus signs. Reject malformed escapes.",
        case([binary("a%20b%2f%00%2B+%25")], binary(b"a b/\0++%")),
        case([binary("%F0%9f%8d%8E")], binary("🍎")),
        case([binary("")], binary("")),
        semantic={"terms": ["URL", "URI", "percent", "decode"]},
    )
    package.memory(
        "field",
        [DATA],
        FIELD,
        parse_field(),
        "Find the colon and trimmed value in one HTTP field. A negative colon means invalid.",
        case([binary("Host: x \t")], {"colon": 4, "start": 6, "end": 7}),
        case([binary("a:\t ")], {"colon": 1, "start": 4, "end": 4}),
        case([binary("x : y")], {"colon": -2, "start": 0, "end": 0}),
        case([binary("y:\x00")], {"colon": -2, "start": 0, "end": 0}),
        public=False,
    )
