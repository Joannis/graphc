"""Strict CRLF parsing and unambiguous length selection for the origin server."""

from .graph import (
    BOOL,
    I64,
    a,
    add,
    at,
    between,
    binary,
    both,
    case,
    choose,
    each,
    either,
    eq,
    field,
    fold,
    length,
    let,
    mul,
    sub,
)
from .http_syntax import (
    DATA,
    MAX_BODY,
    MAX_FIELDS,
    MAX_HEAD,
    MAX_TARGET,
    REQUEST,
    alpha,
    digit,
    http,
    matches,
    one_of,
    record,
    request,
    span,
    update,
    when,
)


def name_and_port():
    """A nonempty ASCII host name or bracketed IPv6 followed by an optional numeric port."""

    def delimiter(at_index, ch, i):
        # The first colon outside brackets starts the optional port.
        found = choose(eq(at(a, 0), 91), eq(ch, 93), eq(ch, 58))
        return choose(
            both(eq(at_index, length(a)), found), choose(eq(ch, 93), add(i, 1), i), at_index
        )

    def port(at_index):
        def step(n, ch, _):
            return choose(both(digit(ch), between(n, 0, 65535)), add(mul(n, 10), sub(ch, 48)), -1)

        number = each(span(a, add(at_index, 1), length(a)), 0, step)
        return choose(
            eq(at_index, length(a)), True, both(eq(at(a, at_index), 58), between(number, 1, 65535))
        )

    def name(data):
        def valid(acc, ch, _):
            return both(acc, either(digit(ch), alpha(ch), one_of(ch, b"-._")))

        return choose(
            eq(at(data, 0), 91),
            choose(
                eq(at(data, sub(length(data), 1)), 93),
                http("ipv6", span(data, 1, sub(length(data), 1))),
                False,
            ),
            each(data, True, valid),
        )

    return choose(
        eq(length(a), 0),
        False,
        let(
            each(a, length(a), delimiter),
            lambda n: choose(["gt", n, 0], both(name(span(a, 0, n)), port(n)), False),
        ),
    )


def ipv6(checked=False):
    # Count one-to-four digit groups and permit at most one double colon.
    # An uncompressed address needs exactly eight groups.
    def state(groups=0, digits=0, compressed=False, pending=False):
        return record(groups=groups, digits=digits, compressed=compressed, pending=pending)

    def step(s, ch, i):
        n = field(s, "groups")
        k = field(s, "digits")
        compressed = field(s, "compressed")
        pending = field(s, "pending")
        fail = state(-1)
        colon = when(
            (["gt", k, 0], state(add(n, 1), 0, compressed, True)),
            (eq(i, 0), state(pending=True)),
            (both(pending, ["not", compressed]), state(n, 0, True, False)),
            default=fail,
        )
        return when(
            (["lt", n, 0], s),
            (eq(ch, 58), colon),
            (
                both(
                    ["lt", k, 4],
                    ["is_ok", http("hex_digit", ch)]
                    if checked
                    else ["ge", http("hex_digit", ch), 0],
                    ["not", both(pending, eq(n, 0))],
                ),
                state(n, add(k, 1), compressed, False),
            ),
            default=fail,
        )

    def done(s):
        count = add(field(s, "groups"), choose(["gt", field(s, "digits"), 0], 1, 0))
        return both(
            ["gt", length(a), 0],
            ["ge", field(s, "groups"), 0],
            ["not", field(s, "pending")],
            choose(field(s, "compressed"), ["lt", count, 8], eq(count, 8)),
        )

    return let(each(a, state(), step), done)


def first_line():
    def split(method=0, query=0, target=0, bad=False):
        return record(method=method, query=query, target=target, bad=bad)

    def step(s, ch, i):
        m = field(s, "method")
        q = field(s, "query")
        t = field(s, "target")
        valid = either(alpha(ch), digit(ch), one_of(ch, b"-._~!$&'()*+,;=:@/?%"))
        return when(
            (either(field(s, "bad"), ["gt", t, 0]), s),
            (
                eq(m, 0),
                choose(
                    eq(ch, 32),
                    split(i, bad=eq(i, 0)),
                    choose(http("token_byte", ch), s, split(bad=True)),
                ),
            ),
            (eq(ch, 32), split(m, choose(eq(q, 0), i, q), i)),
            (both(eq(ch, 63), eq(q, 0)), split(m, i)),
            default=choose(valid, s, split(bad=True)),
        )

    def check(s):
        m = field(s, "method")
        t = field(s, "target")
        q = field(s, "query")
        start = add(m, 1)
        fail = ["literal", REQUEST, request(400)]
        success = record(
            status=0,
            method_end=m,
            path_end=q,
            target_end=t,
            fields_at=add(length(a), 2),
            body_at=0,
            length=-1,
            chunked=False,
            head=matches(span(a, 0, m), "HEAD"),
        )
        return when(
            (either(field(s, "bad"), ["le", t, start]), fail),
            (["gt", sub(t, start), MAX_TARGET], ["literal", REQUEST, request(414)]),
            (
                either(["ne", at(a, start), 47], ["not", http("valid_percent", span(a, start, t))]),
                fail,
            ),
            (matches(span(a, add(t, 1), length(a)), "HTTP/1.1"), success),
            default=["literal", REQUEST, request(505)],
        )

    return let(each(a, split(), step), check)


def scan_fields(max_body=MAX_BODY):
    def state(req, start=0, host=False, fields=0):
        return record(request=req, start=start, host=host, fields=fields)

    def failure(status):
        return state(["literal", REQUEST, request(status)])

    def step(s, i):
        req = field(s, "request")
        start = field(s, "start")
        host = field(s, "host")
        fields = field(s, "fields")
        size = field(req, "length")
        chunked = field(req, "chunked")
        after = add(i, 1)
        bad = failure(400)

        def parse(line):
            def decide(name, value):
                def header(literal):
                    return matches(name, literal, insensitive=True)

                def more(next_request=req, seen=host):
                    return state(next_request, after, seen, add(fields, 1))

                def content_length(count):
                    return when(
                        (either(chunked, ["ne", size, -1], ["lt", count, 0]), bad),
                        (["gt", count, max_body], failure(413)),
                        default=more(update(req, length=count)),
                    )

                return when(
                    (
                        header("host"),
                        choose(both(["not", host], http("host", value)), more(seen=True), bad),
                    ),
                    (header("content-length"), let(http("decimal_length", value), content_length)),
                    (
                        header("transfer-encoding"),
                        choose(
                            both(
                                ["not", chunked],
                                eq(size, -1),
                                matches(value, "chunked", insensitive=True),
                            ),
                            more(update(req, chunked=True)),
                            bad,
                        ),
                    ),
                    (header("expect"), failure(417)),
                    default=more(),
                )

            def use(f):
                colon = field(f, "colon")
                return choose(
                    ["gt", colon, 0],
                    let(
                        span(line, 0, colon),
                        lambda name: let(
                            span(line, field(f, "start"), field(f, "end")),
                            lambda value: decide(name, value),
                        ),
                    ),
                    bad,
                )

            complete = update(req, status=200, body_at=after, length=choose(eq(size, -1), 0, size))
            return when(
                (eq(start, 0), state(http("first_line", line), after)),
                (eq(length(line), 0), choose(host, state(complete), bad)),
                (["ge", fields, MAX_FIELDS], failure(431)),
                default=let(http("field", line), use),
            )

        newline = choose(
            ["gt", i, start],
            choose(eq(at(a, sub(i, 1)), 13), let(span(a, start, sub(i, 1)), parse), bad),
            bad,
        )
        # CR may be the last byte in a fragmented read. Nothing else can
        # follow it except LF, even inside a value.
        carriage = choose(["lt", after, length(a)], choose(eq(at(a, after), 10), s, bad), s)
        return choose(
            eq(field(req, "status"), 0),
            let(
                at(a, i), lambda ch: when((eq(ch, 10), newline), (eq(ch, 13), carriage), default=s)
            ),
            s,
        )

    count = choose(["lt", length(a), MAX_HEAD], length(a), MAX_HEAD)
    start = state(["literal", REQUEST, request(0)])
    return let(
        field(fold(count, start, step, MAX_HEAD), "request"),
        lambda req: choose(
            eq(field(req, "status"), 0),
            choose(
                ["ge", length(a), MAX_HEAD],
                ["literal", REQUEST, request(431)],
                ["literal", REQUEST, request(0)],
            ),
            req,
        ),
    )


def decimal_length(max_body=MAX_BODY):
    def step(n, ch, _):
        # Saturate before multiplying. Even a very long field cannot wrap.
        return choose(
            both(["ge", n, 0], digit(ch)),
            choose(["gt", n, max_body], max_body + 1, add(mul(n, 10), sub(ch, 48))),
            -1,
        )

    return choose(eq(length(a), 0), -1, each(a, 0, step))


def head(package, max_body=MAX_BODY):
    package.memory(
        "ipv6",
        [DATA],
        BOOL,
        ipv6(),
        "Recognize hexadecimal IPv6 groups with optional compression.",
        *(case([binary(x)], True) for x in ("::1", "::", "1:2:3:4:5:6:7:8", "fe80::")),
        *(
            case([binary(x)], False)
            for x in ("", "1:", "1::2::", "12345::", ":::", "1:2:3:4:5:6:7:8::")
        ),
        public=False,
    )
    package.memory(
        "host",
        [DATA],
        BOOL,
        name_and_port(),
        "Validate a server name and optional numeric port, including bracketed IPv6.",
        *(case([binary(x)], True) for x in ("localhost", "example.com:8080", "[::1]:80", "[::]")),
        *(case([binary(x)], False) for x in ("", ":80", "bad name", "a:", "[]", "::1", "a:65536")),
        public=False,
    )
    package.memory(
        "decimal_length",
        [DATA],
        I64,
        decimal_length(max_body),
        "Parse decimal body length with a saturating overflow marker.",
        case([binary("001")], 1),
        case([binary("")], -1),
        case([binary("+2")], -1),
        case([binary("9" * 40)], max_body + 1),
        public=False,
    )
    package.memory(
        "first_line",
        [DATA],
        REQUEST,
        first_line(),
        "Parse an origin-form request line with a case-sensitive method and raw path.",
        case(
            [binary("HEAD /?x HTTP/1.1")],
            request(0, method_end=4, path_end=6, target_end=8, fields_at=19, length=-1, head=True),
        ),
        case([binary("GET /%ZZ HTTP/1.1")], request(400)),
        case([binary("GET / HTTP/1.0")], request(505)),
        public=False,
    )
    package.memory(
        "scan_fields",
        [DATA],
        REQUEST,
        scan_fields(max_body),
        "Validate the request line and fields before selecting a body framing.",
        case(
            [binary("GET / HTTP/1.1\r\nHost: x\r\n\r\n")],
            request(200, method_end=3, path_end=5, target_end=5, fields_at=16, body_at=27),
        ),
        case([binary("GET / HTTP/1.1\r\n")], request(0)),
        case([binary("GET / HTTP/1.1\r\n\r\n")], request(400)),
        public=False,
    )
