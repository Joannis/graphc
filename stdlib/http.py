"""HTTP/1.1 request and response capabilities."""

from .graph import (
    BOOL,
    BYTES,
    I64,
    Package,
    a,
    add,
    at,
    b,
    binary,
    both,
    c,
    case,
    choose,
    copy,
    d,
    eq,
    field,
    fold,
    guard,
    let,
    sub,
)
from .http_body import framing
from .http_head import head
from .http_response import response
from .http_syntax import (
    DATA,
    MAX_HEAD,
    METHOD,
    NAME,
    PATH,
    REQUEST,
    http,
    record,
    same,
    span,
    syntax,
)


def header():
    # Keep offsets relative to the original message. A missing field and
    # a present field with an empty value have distinct start offsets.
    first = field(b, "fields_at")
    stop = sub(field(b, "body_at"), 2)

    def state(line, start=-1, count=0):
        return record(line=line, start=start, count=count)

    def step(s, n):
        i = add(first, n)
        line = field(s, "line")
        next_line = add(i, 1)

        def inspect(data):
            def check(f):
                colon = field(f, "colon")
                start = field(f, "start")
                value = state(next_line, add(line, start), sub(field(f, "end"), start))
                return guard(
                    ["gt", colon, 0],
                    choose(
                        same(span(data, 0, colon), c, insensitive=True), value, state(next_line)
                    ),
                )

            return let(http("field", data), check)

        return choose(
            both(eq(field(s, "start"), -1), eq(at(a, i), 10)),
            let(span(a, line, sub(i, 1)), inspect),
            s,
        )

    found = fold(sub(stop, first), state(first), step, MAX_HEAD)
    return guard(
        eq(field(b, "status"), 200),
        let(found, lambda s: record(start=field(s, "start"), count=field(s, "count"))),
    )


def routes(p):
    data = b"GET /%41?q=1 HTTP/1.1\r\nHost: local\r\nX-Test:  a\tb \r\n\r\n"
    parsed = {
        "status": 200,
        "method_end": 3,
        "path_end": 8,
        "target_end": 12,
        "fields_at": 23,
        "body_at": 53,
        "length": 0,
        "head": False,
        "chunked": False,
    }
    inputs = [binary(data), parsed]
    ok = eq(field(b, "status"), 200)
    method = span(a, 0, field(b, "method_end"))
    path = span(a, add(field(b, "method_end"), 1), field(b, "path_end"))
    p.memory(
        "route",
        [DATA, REQUEST, METHOD, PATH],
        BOOL,
        choose(ok, both(same(method, c), same(path, d)), False),
        "Match an exact HTTP method and raw path, excluding the query. "
        "Pass the same bytes used to parse the request.",
        case([*inputs, "GET", "/%41"], True),
        case([*inputs, "GET", "/A"], False),
        case([*inputs, "HEAD", "/%41"], False),
        case([*inputs, "GET", "/%41?q=1"], False),
        semantic={
            "terms": ["route", "router", "HTTP", "method", "path"],
            "limitations": ["Inline patterns hold 10 method and 38 raw path characters."],
        },
    )
    p.memory(
        "path",
        [DATA, REQUEST],
        BYTES,
        guard(ok, http("url_decode", path)),
        "Decode the URL path to bytes once after routing. No query or path normalization.",
        case(inputs, binary("/A")),
        requires=ok,
    )
    end = field(b, "target_end")
    start = field(b, "path_end")
    query = span(a, choose(eq(start, end), end, add(start, 1)), end)
    p.memory(
        "query",
        [DATA, REQUEST],
        BYTES,
        guard(ok, copy(BYTES, query)),
        "Copy the raw HTTP query without its leading question mark, preserving escapes.",
        case(inputs, binary("q=1")),
        requires=ok,
    )
    p.memory(
        "header",
        [DATA, REQUEST, NAME],
        {"record": {"start": I64, "count": I64}},
        header(),
        "Find the first case-insensitive header and return its trimmed byte span. "
        "A missing header has start -1. Supply the original request bytes.",
        case([*inputs, "X-tESt"], {"start": 45, "count": 3}),
        case([*inputs, "host"], {"start": 29, "count": 5}),
        case([*inputs, "missing"], {"start": -1, "count": 0}),
        requires=ok,
    )


def http_package():
    p = Package("http", dependencies=["string"])
    syntax(p)
    head(p)
    framing(p)
    routes(p)
    response(p)
    return p
