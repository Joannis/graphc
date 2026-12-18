"""HTTP/1.1 response serialization into GraphC's ordinary staged byte output."""

from .graph import (
    BOOL,
    I64,
    LIMIT,
    a,
    add,
    at,
    b,
    between,
    binary,
    both,
    c,
    call,
    case,
    choose,
    d,
    each,
    either,
    eq,
    fold,
    guard,
    length,
    let,
    result,
    seq,
)
from .http_syntax import DATA, NAME, field_byte, http, lower, when

MEDIA = {
    "text": "text/plain; charset=utf-8",
    "html": "text/html; charset=utf-8",
    "json": "application/json",
    "binary": "application/octet-stream",
}
MIME = {"enum": list(MEDIA)}
STATUS = {
    200: "OK",
    201: "Created",
    202: "Accepted",
    204: "No Content",
    301: "Moved Permanently",
    302: "Found",
    303: "See Other",
    304: "Not Modified",
    307: "Temporary Redirect",
    308: "Permanent Redirect",
    400: "Bad Request",
    401: "Unauthorized",
    403: "Forbidden",
    404: "Not Found",
    405: "Method Not Allowed",
    408: "Request Timeout",
    409: "Conflict",
    410: "Gone",
    411: "Length Required",
    413: "Content Too Large",
    414: "URI Too Long",
    415: "Unsupported Media Type",
    417: "Expectation Failed",
    422: "Unprocessable Content",
    429: "Too Many Requests",
    431: "Request Header Fields Too Large",
    500: "Internal Server Error",
    501: "Not Implemented",
    502: "Bad Gateway",
    503: "Service Unavailable",
    504: "Gateway Timeout",
    505: "HTTP Version Not Supported",
}


def emit(text):
    return ["emit_text", text]


def status_line(code):
    return f"HTTP/1.1 {code} {STATUS[code]}\r\nConnection: close\r\n"


def response_head(status, media, size):
    prefix = status_line(status)
    if status not in (204, 304):
        prefix += f"Content-Type: {MEDIA[media]}\r\nContent-Length: {size}\r\n"
    return prefix + "\r\n"


def begin():
    status = when(*((eq(a, n), emit(status_line(n))) for n in STATUS), default=guard(False, 0))
    content_type = when(
        *(
            (
                eq(b, ["literal", MIME, name]),
                emit("Content-Type: " + label + "\r\nContent-Length: "),
            )
            for name, label in MEDIA.items()
        ),
        default=guard(False, 0),
    )
    fields = add(content_type, add(call("std.string.emit_i64", c), emit("\r\n")))
    framing = choose(either(eq(a, 204), eq(a, 304)), guard(eq(c, 0), 0), fields)
    return guard(between(c, 0, LIMIT), add(status, framing))


def custom():
    # The standard serializer owns framing. No caller-supplied field may
    # switch protocols or reinterpret the bytes that follow the head.
    def name_step(buf, i):
        ch = at(a, i)
        return guard(http("token_byte", ch), ["append", buf, lower(ch)])

    name = fold(length(a), ["string", 40], name_step, 40)
    blocked = (
        "connection",
        "content-length",
        "content-type",
        "transfer-encoding",
        "trailer",
        "upgrade",
        "keep-alive",
        "proxy-connection",
        "te",
    )
    permitted = let(name, lambda key: both(*(["ne", key, ["literal", NAME, n]] for n in blocked)))
    valid = each(b, True, lambda accepted, ch, i: both(accepted, field_byte(ch)))
    write_name = fold(length(a), 0, lambda _, i: ["emit", at(a, i)], 40)
    return guard(
        both(["gt", length(a), 0], permitted, valid),
        seq(
            write_name,
            emit(": "),
            ["emit_bytes", b],
            emit("\r\n"),
            add(4, add(length(a), length(b))),
        ),
    )


def response(package):
    def size(args, text):
        return case(args, len(text.encode()), output=text)

    one = response_head(200, "html", 141)
    package.add(
        "begin_response",
        [I64, MIME, I64],
        I64,
        begin(),
        "Start an HTTP response with status, connection close, media type and byte length. "
        "Append custom fields before finish_headers.",
        size([200, "html", 141], one[:-2]),
        size([204, "text", 0], status_line(204)),
        size([404, "json", 0], response_head(404, "json", 0)[:-2]),
        effects=["output"],
        semantic={"limitations": ["Supported status codes: " + ", ".join(map(str, STATUS)) + "."]},
    )
    package.memory(
        "write_header",
        [NAME, DATA],
        I64,
        custom(),
        "Write a custom HTTP response header. Reject control bytes and reserved framing fields.",
        size(["X-Test", binary("one")], "X-Test: one\r\n"),
        size(["Allow", binary("GET, HEAD")], "Allow: GET, HEAD\r\n"),
        effects=["output"],
    )
    package.add(
        "finish_headers",
        [],
        I64,
        emit("\r\n"),
        "Terminate the HTTP response fields with an empty CRLF line.",
        size([], "\r\n"),
        effects=["output"],
        ensures=both(
            eq(result, 2),
            eq(["output_length"], 2),
            eq(["output_byte", 0], 13),
            eq(["output_byte", 1], 10),
        ),
    )
    package.add(
        "response_head",
        [I64, MIME, I64],
        I64,
        add(http("begin_response", a, b, c), http("finish_headers")),
        "Write a complete HTTP response head, including the body byte length. "
        "For HEAD omit the body but supply its GET length.",
        size([200, "html", 141], one),
        size([413, "text", 0], response_head(413, "text", 0)),
        size([304, "binary", 0], response_head(304, "binary", 0)),
        effects=["output"],
    )
    msg = response_head(200, "text", 3)
    package.memory(
        "respond",
        [I64, MIME, DATA, BOOL],
        I64,
        add(http("response_head", a, b, length(c)), choose(d, 0, ["emit_bytes", c])),
        "Serialize an HTTP response from status, media type and binary body. "
        "Pass the parsed head flag to suppress content on HEAD.",
        size([200, "text", binary("✓"), False], msg + "✓"),
        size([200, "text", binary("✓"), True], msg),
        size([200, "json", binary("{}"), False], response_head(200, "json", 2) + "{}"),
        effects=["output"],
        semantic={"terms": ["HTTP", "response", "serialize", "HEAD", "body", "Content-Length"]},
    )
