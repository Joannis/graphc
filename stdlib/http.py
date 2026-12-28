"""HTTP/1.1 request and response capabilities."""

from .graph import (
    BOOL,
    BYTES,
    I64,
    Package,
    Result,
    a,
    add,
    append_validated,
    at,
    b,
    between,
    binary,
    both,
    c,
    case,
    choose,
    copy,
    d,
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
    result,
    sub,
)
from .http_body import body, chunks, framing, parse
from .http_head import head, ipv6
from .http_response import response
from .http_syntax import (
    DATA,
    MAX_BODY,
    MAX_HEAD,
    METHOD,
    NAME,
    PATH,
    REQUEST,
    digit,
    http,
    lower,
    record,
    same,
    span,
    syntax,
    url_decode,
    valid_percent,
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


def route_matches():
    method = span(a, 0, field(b, "method_end"))
    path = span(a, add(field(b, "method_end"), 1), field(b, "path_end"))
    return both(same(method, c), same(path, d))


def valid_header_cursor(max_body=MAX_BODY):
    # A caller may advance fields_at to search for duplicates. Reconstruct
    # every other offset from the bytes and only accept a complete line
    # boundary. Never subtract from, or index with, an unchecked cursor.
    cursor = field(b, "fields_at")

    def matches(parsed):
        bounds = between(cursor, field(parsed, "fields_at"), sub(field(parsed, "body_at"), 2))
        same_request = eq(["with", parsed, "fields_at", cursor], b)
        crlf = both(eq(at(a, sub(cursor, 2)), 13), eq(at(a, sub(cursor, 1)), 10))
        return choose(both(bounds, same_request), crlf, False)

    return let(
        http("parse", a, max_body),
        lambda parsed: choose(["is_ok", parsed], let(["unwrap", parsed], matches), False),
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
    path = span(a, add(field(b, "method_end"), 1), field(b, "path_end"))
    p.memory(
        "route",
        [DATA, REQUEST, METHOD, PATH],
        BOOL,
        choose(ok, route_matches(), False),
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


def http_package(*, max_body=MAX_BODY):
    p = Package("http", dependencies=["string"])
    syntax(p)
    head(p, max_body)
    framing(p, max_body)
    routes(p)
    response(p)
    return p


def checked_http(p, *, max_body=MAX_BODY):
    nibble = Result(I64, {"enum": ["invalid_digit"]})
    decoded = nibble.check(
        either(digit(a), between(lower(a), 97, 102)),
        choose(digit(a), sub(a, 48), sub(lower(a), 87)),
        "invalid_digit",
    )
    p.replace(
        "hex_digit",
        nibble.type,
        decoded,
        "Decode an ASCII hex digit or report invalid_digit.",
        case([48], {"ok": 0}),
        case([65], {"ok": 10}),
        case([102], {"ok": 15}),
        case([71], {"error": "invalid_digit"}),
        ensures=eq(result, decoded),
    )
    p.reimplement("valid_percent", valid_percent(checked=True))
    p.reimplement("url_decode", url_decode(checked=True))
    url = Result(I64, {"enum": ["invalid_escape", "insufficient_memory"]})
    escapes = each(a, 0, lambda n, ch, _: choose(eq(ch, 37), add(n, 1), n))
    p.memory(
        "url_decode_checked",
        [DATA, exclusive(BYTES)],
        url.type,
        choose(
            http("valid_percent", a),
            append_validated(
                url, b, sub(length(a), mul(2, escapes)), url_decode(checked=True, destination=b)
            ),
            url.fail("invalid_escape"),
        ),
        "Append percent-decoded bytes, preserving literal plus. Leave output intact on failure.",
        case([binary("%25%FF+"), binary("/")], {"ok": 3}),
        case([binary(""), binary("")], {"ok": 0}),
        case([binary("a%4Z"), binary("")], {"error": "invalid_escape"}),
        case([binary("a%"), binary("")], {"error": "invalid_escape"}),
    )
    p.reimplement("ipv6", ipv6(checked=True))
    p.reimplement("chunks", guard(between(b, 0, max_body), chunks(a, b, checked=True)))
    p.reimplement("body", body(checked=True, max_body=max_body))

    def checked_tests(name):
        for test in p.functions[name]["tests"]:
            expected = test["expected"]
            status = expected["status"]
            yield test | {"expected": {"ok": expected} if status == 200 else {"error": status}}

    message = Result(REQUEST, I64)
    parsed = choose(
        between(b, 0, max_body),
        let(
            parse(max_body),
            lambda req: message.check(eq(field(req, "status"), 200), req, field(req, "status")),
        ),
        message.fail(-1),
    )
    description = (
        "Return a complete HTTP/1.1 request. Error 0 means more bytes are needed, "
        "positive errors are HTTP status codes and -1 means an invalid body limit."
    )
    p.replace(
        "parse",
        message.type,
        parsed,
        description,
        *checked_tests("parse"),
        case([binary(""), -1], {"error": -1}),
        case([binary(""), max_body + 1], {"error": -1}),
        semantic={"limitations": p.functions["parse"]["semantic"]["limitations"]},
    )
    p.replace(
        "read_request",
        message.type,
        http("parse", ["input_view"], a),
        "Parse the TCP input snapshot. " + description,
        *checked_tests("read_request"),
    )

    # Invalid request metadata must not become an ordinary route miss.
    status = eq(field(b, "status"), 200)
    route = p.functions["route"]
    p.reimplement("route", guard(status, route_matches()))
    route["semantic"]["requires"] = status
    route["semantic"]["specification_version"] = 3
    previous = p.functions["header"]
    selected = Result(
        previous["payload"]["interface"]["result"], {"enum": ["not_found", "invalid_request"]}
    )

    def headers():
        for test in previous["tests"]:
            value = test["expected"]
            yield test | {
                "expected": {"ok": value} if value["start"] >= 0 else {"error": "not_found"}
            }

    wire, request, name = previous["tests"][0]["args"]
    next_field = bytes.fromhex(wire["hex"]).index(b"X-Test:")
    p.replace(
        "header",
        selected.type,
        choose(
            valid_header_cursor(max_body),
            let(
                header(),
                lambda value: selected.check(["ge", field(value, "start"), 0], value, "not_found"),
            ),
            selected.fail("invalid_request"),
        ),
        "Find the first case-insensitive header at or after fields_at. Supply the original "
        "request bytes and an optional later header line boundary. Distinguish invalid_request "
        "and not_found from a present empty value.",
        *headers(),
        case([wire, request | {"fields_at": next_field}, name], {"ok": {"start": 45, "count": 3}}),
        case([wire, request | {"fields_at": next_field}, "host"], {"error": "not_found"}),
        *(
            case([wire, request | change, name], {"error": "invalid_request"})
            for change in (
                {"fields_at": -1},
                {"fields_at": next_field + 1},
                {"fields_at": request["body_at"]},
                {"body_at": 200},
                {"path_end": -1},
            )
        ),
    )
