"""Bounded byte framing. The same chunk decoder sizes and copies the body."""

from .graph import (
    BYTES,
    I64,
    a,
    add,
    b,
    between,
    binary,
    both,
    build,
    case,
    choose,
    copy,
    each,
    eq,
    field,
    guard,
    length,
    let,
    mul,
    seq,
    sub,
)
from .http_syntax import (
    DATA,
    MAX_BODY,
    MAX_OVERHEAD,
    REQUEST,
    http,
    record,
    request,
    span,
    update,
    when,
)

CHUNK = {"record": {"mode": I64, "remaining": I64, "length": I64, "status": I64}}
FIRST, DIGITS, SIZE_LF, DATA_BYTE, DATA_CR, DATA_LF, FINAL_CR, FINAL_LF = range(8)


def chunks(data, maximum, out=None, *, checked=False):
    """Recognize plain hex chunks with CRLF delimiters and an empty trailer section."""

    def state(mode=FIRST, remaining=0, total=0, status=0):
        return record(mode=mode, remaining=remaining, length=total, status=status)

    def step(s, ch, i):
        mode = field(s, "mode")
        n = field(s, "remaining")
        total = field(s, "length")
        status = field(s, "status")
        invalid = state(status=400)
        too_big = state(status=413)

        def digit(hex_value):
            # n never exceeds the remaining budget before multiplication.
            if checked:
                size = add(mul(n, 16), ["unwrap", hex_value])
                return when(
                    (["not", ["is_ok", hex_value]], invalid),
                    (["gt", add(total, size), maximum], too_big),
                    default=state(DIGITS, size, total),
                )
            size = add(mul(n, 16), hex_value)
            return when(
                (both(eq(ch, 13), eq(mode, DIGITS)), state(SIZE_LF, n, total)),
                (["lt", hex_value, 0], invalid),
                (["gt", add(total, size), maximum], too_big),
                default=state(DIGITS, size, total),
            )

        received = state(choose(eq(n, 1), DATA_CR, DATA_BYTE), sub(n, 1), add(total, 1))
        if out is not None:
            received = seq(["push", out, ch], received)

        size_byte = let(http("hex_digit", ch), digit)
        if checked:
            # A CR after digits ends the size. It is not a hex digit and
            # must not create a pending parse Result on that path.
            size_byte = choose(
                both(eq(ch, 13), eq(mode, DIGITS)), state(SIZE_LF, n, total), size_byte
            )
        return when(
            (eq(status, 200), invalid),
            (["ne", status, 0], s),
            (eq(mode, DATA_BYTE), received),
            (["ge", sub(i, total), MAX_OVERHEAD], too_big),
            (["le", mode, DIGITS], size_byte),
            (
                eq(mode, SIZE_LF),
                choose(eq(ch, 10), state(choose(eq(n, 0), FINAL_CR, DATA_BYTE), n, total), invalid),
            ),
            (eq(mode, DATA_CR), choose(eq(ch, 13), state(DATA_LF, 0, total), invalid)),
            (eq(mode, DATA_LF), choose(eq(ch, 10), state(FIRST, 0, total), invalid)),
            (eq(mode, FINAL_CR), choose(eq(ch, 13), state(FINAL_LF, 0, total), invalid)),
            default=choose(eq(ch, 10), state(total=total, status=200), invalid),
        )

    return each(data, state(), step)


def parse(max_body=MAX_BODY):
    def size(req):
        start = field(req, "body_at")
        declared = field(req, "length")
        n = sub(length(a), start)

        def finish(chunk):
            status = field(chunk, "status")
            return choose(
                eq(status, 200),
                update(req, length=field(chunk, "length")),
                update(["literal", REQUEST, request(0)], status=status),
            )

        return when(
            (["ne", field(req, "status"), 200], req),
            (
                field(req, "chunked"),
                choose(
                    ["gt", n, add(b, MAX_OVERHEAD)],
                    ["literal", REQUEST, request(413)],
                    let(http("chunks", span(a, start, length(a)), b), finish),
                ),
            ),
            (["gt", declared, b], ["literal", REQUEST, request(413)]),
            (["lt", n, declared], ["literal", REQUEST, request(0)]),
            (["gt", n, declared], ["literal", REQUEST, request(400)]),
            default=req,
        )

    return guard(between(b, 0, max_body), let(http("scan_fields", a), size))


def body(checked=False, *, max_body=MAX_BODY):
    n = field(b, "length")

    def extract(data):
        def fill(out):
            return let(
                chunks(data, n, out, checked=checked),
                lambda s: guard(both(eq(field(s, "status"), 200), eq(length(out), n))),
            )

        return choose(
            field(b, "chunked"),
            build(BYTES, n, fill),
            guard(eq(length(data), n), copy(BYTES, data)),
        )

    return guard(
        both(eq(field(b, "status"), 200), between(n, 0, max_body)),
        let(span(a, field(b, "body_at"), length(a)), extract),
    )


def framing(package, max_body=MAX_BODY):
    raw = b"2\r\nab\r\n3\r\nc\x00d\r\n0\r\n\r\n"
    first_line = "POST /x HTTP/1.1\r\n"
    start = first_line + "Host: x\r\n"
    fixed = (start + "Content-Length: 5\r\n\r\n").encode()
    chunked = (start + "Transfer-Encoding: Chunked\r\n\r\n").encode()

    def meta(data):
        return request(
            200,
            method_end=4,
            path_end=7,
            target_end=7,
            fields_at=len(first_line),
            body_at=len(data),
            length=5,
            chunked=data == chunked,
        )

    package.memory(
        "chunks",
        [DATA, I64],
        CHUNK,
        guard(between(b, 0, max_body), chunks(a, b)),
        "Measure decoded HTTP chunks and reject incomplete or malformed framing.",
        case([binary(raw), 5], {"mode": 0, "remaining": 0, "length": 5, "status": 200}),
        case([binary(raw[:-1]), 5], {"mode": FINAL_LF, "remaining": 0, "length": 5, "status": 0}),
        case([binary("f" * 32), max_body], {"mode": 0, "remaining": 0, "length": 0, "status": 413}),
        case([binary("Z"), 0], {"mode": 0, "remaining": 0, "length": 0, "status": 400}),
        public=False,
    )
    package.memory(
        "parse",
        [DATA, I64],
        REQUEST,
        parse(max_body),
        "Parse one HTTP/1.1 request from bytes under a decoded body limit. "
        "Status 0 needs more bytes, 200 is complete, other statuses are HTTP errors.",
        case([binary(fixed + b"hello"), 5], meta(fixed)),
        case([binary(chunked + raw), 5], meta(chunked)),
        case([binary(fixed + b"he"), 5], request(0)),
        case([binary(fixed + b"extra!"), 5], request(400)),
        case([binary(fixed), 4], request(413)),
        case([binary(chunked + raw), 4], request(413)),
        case(
            [binary(start + "Content-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n"), 1],
            request(400),
        ),
        case([binary(start + "Expect: 100-continue\r\n\r\n"), 5], request(417)),
        case([binary(start + "Host: x\r\n\r\n"), 0], request(400)),
        requires=between(b, 0, max_body),
        semantic={
            "terms": ["HTTP", "request", "parse", "headers", "chunked", "Content-Length", "server"],
            "limitations": [
                "Origin-form HTTP/1.1, one message, 16 KiB head, 100 fields, 8 KiB target, "
                f"{max_body // (1024 * 1024)} MiB body.",
                "No extensions, trailers, pipelining, protocol upgrades or 100-continue handshake.",
            ],
        },
    )
    package.memory(
        "read_request",
        [I64],
        REQUEST,
        http("parse", ["input_view"], a),
        "Parse the accumulated TCP input snapshot with a maximum decoded body size in bytes.",
        case([5], meta(fixed), input=fixed + b"hello"),
        case([5], request(0), input=fixed),
        effects=["input"],
        requires=between(a, 0, max_body),
    )
    package.memory(
        "body",
        [DATA, REQUEST],
        BYTES,
        body(max_body=max_body),
        "Copy the binary HTTP body, removing chunk framing. Pass the original bytes and parsed request.",
        case([binary(fixed + b"hello"), meta(fixed)], binary("hello")),
        case([binary(chunked + raw), meta(chunked)], binary(b"abc\x00d")),
        requires=eq(field(b, "status"), 200),
    )
