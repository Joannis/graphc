"""Strict UTF-8, hexadecimal and padded Base64 with canonical trailing bits."""

from .graph import (
    BYTES,
    I64,
    TEXT,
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
    build,
    call,
    case,
    choose,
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


def is_hex_digit(ch):
    return either(between(ch, 48, 57), between(ch, 65, 70), between(ch, 97, 102))


def hex_value(folded):
    if folded:
        # ASCII upper- and lowercase hex letters differ in bit five only.
        lower = ["bit_or", a, 32]
        letter = guard(between(lower, 97, 102), sub(lower, 87))
    else:
        letter = choose(between(a, 65, 70), sub(a, 55), guard(between(a, 97, 102), sub(a, 87)))
    return choose(between(a, 48, 57), sub(a, 48), letter)


def hexadecimal(out):
    def digit(n):
        return ["push", out, add(n, choose(["lt", n, 10], 48, 87))]

    return each(a, 0, lambda _, x, i: seq(digit(["div", x, 16]), digit(["rem", x, 16])))


def from_hex(out, checked=False):
    def digit(i):
        value = call("std.encoding.hex_value", at(a, i))
        return require_success(value) if checked else value

    def pair(_, i):
        index = mul(2, i)
        return ["push", out, add(mul(digit(index), 16), digit(add(index, 1)))]

    return fold(["div", length(a), 2], 0, pair)


def utf8():
    def width(ch, one, two, three, four):
        return choose(
            ["lt", ch, 128],
            one,
            choose(["lt", ch, 2048], two, choose(["lt", ch, 65536], three, four)),
        )

    n = each(a, 0, lambda total, ch, _: add(total, width(ch, 1, 2, 3, 4)))

    def fill(out):
        def step(_, ch, i):
            def leading(marker, offset):
                return ["push", out, add(marker, ["lshr", ch, offset])]

            def tail(offset):
                return ["push", out, add(128, ["bit_and", ["lshr", ch, offset], 63])]

            return width(
                ch,
                ["push", out, ch],
                seq(leading(192, 6), tail(0)),
                seq(leading(224, 12), tail(6), tail(0)),
                seq(leading(240, 18), tail(12), tail(6), tail(0)),
            )

        return each(a, 0, step)

    return build(BYTES, n, fill)


def base64_digit():
    return choose(
        ["lt", a, 26],
        add(a, 65),
        choose(
            ["lt", a, 52], add(a, 71), choose(["lt", a, 62], sub(a, 4), choose(eq(a, 62), 43, 47))
        ),
    )


def base64_value():
    return choose(
        between(a, 65, 90),
        sub(a, 65),
        choose(
            between(a, 97, 122),
            sub(a, 71),
            choose(between(a, 48, 57), add(a, 4), choose(eq(a, 43), 62, guard(eq(a, 47), 63))),
        ),
    )


def encode64():
    blocks = ["div", add(length(a), 2), 3]

    def fill(out):
        def step(_, i):
            pos = mul(i, 3)
            left = sub(length(a), pos)
            x = at(a, pos)
            y = choose(["gt", left, 1], at(a, add(pos, 1)), 0)
            z = choose(["gt", left, 2], at(a, add(pos, 2)), 0)
            word = add(mul(x, 65536), add(mul(y, 256), z))

            def write(bits):
                def digit(offset):
                    six = ["bit_and", ["lshr", bits, offset], 63]
                    return call("std.encoding.base64_digit", six)

                return seq(
                    ["push", out, digit(18)],
                    ["push", out, digit(12)],
                    ["push", out, choose(["gt", left, 1], digit(6), 61)],
                    ["push", out, choose(["gt", left, 2], digit(0), 61)],
                )

            return let(word, write)

        return fold(blocks, 0, step)

    return build(TEXT, mul(blocks, 4), fill)


def decode64(destination=None):
    blocks = ["div", length(a), 4]

    def fill(out):
        def step(_, i):
            start = mul(i, 4)
            last = eq(add(i, 1), blocks)

            def char(offset):
                return at(a, add(start, offset))

            def digit(offset):
                return call("std.encoding.base64_value", char(offset))

            pad2 = both(last, eq(char(2), 61))
            pad1 = both(last, eq(char(3), 61))
            high = add(mul(digit(0), 64), digit(1))
            low = add(mul(choose(pad2, 0, digit(2)), 64), choose(pad1, 0, digit(3)))

            def write(word):
                # The last one or two missing bytes, including any unused
                # low bits in the previous digit, must be exactly zero.
                def byte(shift):
                    return ["push", out, ["bit_and", ["lshr", word, shift], 255]]

                valid = choose(
                    pad2,
                    both(pad1, eq(["bit_and", word, 65535], 0)),
                    choose(pad1, eq(["bit_and", word, 255], 0), True),
                )
                return guard(
                    valid, seq(byte(16), choose(pad2, 0, byte(8)), choose(pad1, 0, byte(0)))
                )

            return let(add(mul(high, 4096), low), write)

        return fold(blocks, 0, step)

    if destination is not None:
        return fill(destination)
    return guard(eq(["rem", length(a), 4], 0), build(BYTES, mul(blocks, 3), fill))


def encoding_package(version):
    p = Package("encoding", version)
    folded = version in ("2.1.0", "2.2.0")
    data, text = view(BYTES), view(TEXT)
    word = ["cast", I64, a]
    high, low = ["lshr", word, 8], ["bit_and", word, 255]
    wire = both(
        eq(result, 2),
        eq(["output_length"], 2),
        eq(["output_byte", 0], high),
        eq(["output_byte", 1], low),
    )
    direct = seq(["emit", high], ["emit", low], 2)
    buffered = let(
        ["alloc", BYTES, 2],
        lambda owner: mut(
            owner, lambda out: seq(["push", out, high], ["push", out, low], ["emit_bytes", out])
        ),
    )
    for strategy, body, arena in (("direct", direct, False), ("buffered", buffered, True)):
        # A fresh descriptor and two reserved bytes cost 50 bytes.
        p.add(
            "u16_be_" + strategy,
            ["u16"],
            I64,
            body,
            "Write an unsigned 16-bit integer as two big-endian output bytes.",
            case([4660], 2, output=b"\x12\x34"),
            case([65535], 2, output=b"\xff\xff"),
            effects=["memory", "output"] if arena else ["output"],
            requires=["ge", ["memory_limit"], 50] if arena else True,
            ensures=both(wire, eq(["memory_peak"], 50)) if arena else wire,
            semantic={
                "key": "encoding.u16_be",
                "variant": strategy,
                "strategy": strategy,
                "terms": ["network order", "binary", "serialization"],
                "properties": ["big_endian_u16"],
                "limitations": ["The memory bound assumes a fresh arena."] if arena else [],
            },
        )
    p.add(
        "hex_value",
        [I64],
        I64,
        hex_value(folded),
        "Decode one ASCII hexadecimal scalar, rejecting other characters.",
        case([65], 10),
        case([102], 15),
        case([48], 0),
        requires=is_hex_digit(a),
        ensures=between(result, 0, 15),
        semantic={"version": 2 if folded else 1},
    )
    p.memory(
        "hex_encode",
        [data],
        TEXT,
        build(TEXT, mul(2, length(a)), hexadecimal),
        "Encode bytes as lowercase hexadecimal.",
        case([binary(b"\x00\x7f\xab\xff")], "007fabff"),
    )
    p.memory(
        "hex_decode",
        [text],
        BYTES,
        guard(eq(["rem", length(a), 2], 0), build(BYTES, ["div", length(a), 2], from_hex)),
        "Decode pairs of hexadecimal digits in either case.",
        case(["00aBff"], binary(b"\x00\xab\xff")),
        case([""], binary(b"")),
    )
    sample = "\0A¢水🦊\U0010ffff"
    p.memory(
        "utf8_encode",
        [text],
        BYTES,
        utf8(),
        "Encode all Unicode scalars as UTF-8.",
        case([sample], binary(sample)),
        case([""], binary("")),
    )
    p.memory(
        "utf8_decode",
        [data],
        TEXT,
        ["utf8", a],
        "Decode UTF-8, rejecting malformed input.",
        case([binary(sample)], sample),
        case([binary("")], ""),
    )
    p.add(
        "base64_digit",
        [I64],
        I64,
        guard(between(a, 0, 63), base64_digit()),
        "Map six bits to the standard Base64 alphabet.",
        case([63], 47),
        public=False,
    )
    p.add(
        "base64_value",
        [I64],
        I64,
        base64_value(),
        "Read a non-padding Base64 character.",
        case([43], 62),
        public=False,
    )
    vectors = [
        (b"", ""),
        (b"f", "Zg=="),
        (b"fo", "Zm8="),
        (b"foo", "Zm9v"),
        (b"\xfb\xff\x00\xfd", "+/8A/Q=="),
    ]
    p.memory(
        "base64_encode",
        [data],
        TEXT,
        encode64(),
        "Encode bytes using the standard Base64 alphabet with padding.",
        *(case([binary(src)], wire) for src, wire in vectors),
    )
    p.memory(
        "base64_decode",
        [text],
        BYTES,
        decode64(),
        "Decode padded Base64. Reject whitespace, misplaced padding and nonzero pad bits.",
        *(case([wire], binary(src)) for src, wire in vectors),
    )
    if version == "2.2.0":
        add_checked_hex(p)
    return p


def add_checked_hex(p):
    status = {"enum": ["ok", "odd_length", "invalid_digit"]}

    def decoded(label, data):
        return ["record", {"status": ["literal", status, label], "data": data}]

    def check_pair(valid, i):
        # Match hex_decode's loop bound in pairs, reading each scalar once.
        index = mul(2, i)
        digits = both(let(at(a, index), is_hex_digit), let(at(a, add(index, 1)), is_hex_digit))
        return choose(valid, digits, False)

    empty = ["alloc", BYTES, 0]
    p.memory(
        "hex_decode_checked",
        [view(TEXT)],
        {"record": {"status": status, "data": BYTES}},
        choose(
            eq(["rem", length(a), 2], 0),
            choose(
                fold(["div", length(a), 2], True, check_pair),
                decoded("ok", call("std.encoding.hex_decode", a)),
                decoded("invalid_digit", empty),
            ),
            decoded("odd_length", empty),
        ),
        "Decode ASCII hexadecimal pairs in either case. Check status before using data. "
        "Both odd_length and invalid_digit return empty bytes.",
        case(["00aBff"], {"status": "ok", "data": binary(b"\x00\xab\xff")}),
        case([""], {"status": "ok", "data": binary(b"")}),
        case(["abc"], {"status": "odd_length", "data": binary(b"")}),
        case(["00x0"], {"status": "invalid_digit", "data": binary(b"")}),
        case(["ff0Ｆ"], {"status": "invalid_digit", "data": binary(b"")}),
        semantic={"terms": ["decoder", "validation"]},
    )


def checked_base64(outcome):
    size = length(a)
    pad = choose(
        eq(size, 0),
        0,
        choose(eq(at(a, sub(size, 1)), 61), choose(eq(at(a, sub(size, 2)), 61), 2, 1), 0),
    )

    def validate(padding):
        digits = sub(size, padding)
        stage = {"enum": ["valid", "invalid_digit", "invalid_padding"]}

        def flag(kind):
            return ["literal", stage, kind]

        def check(state, ch, index):
            valid = either(
                between(ch, 65, 90),
                between(ch, 97, 122),
                between(ch, 48, 57),
                eq(ch, 43),
                eq(ch, 47),
            )
            return choose(
                both(eq(state, flag("valid")), ["lt", index, digits]),
                choose(
                    eq(ch, 61),
                    flag("invalid_padding"),
                    choose(valid, state, flag("invalid_digit")),
                ),
                state,
            )

        def finish(state):
            last = call("std.encoding.base64_value", at(a, sub(digits, 1)))
            zero = eq(["bit_and", last, choose(eq(padding, 1), 3, 15)], 0)
            valid_padding = choose(eq(padding, 0), True, zero)
            count = sub(mul(["div", size, 4], 3), padding)
            return choose(
                eq(state, flag("invalid_digit")),
                outcome.fail("invalid_digit"),
                choose(
                    choose(eq(state, flag("valid")), valid_padding, False),
                    append_validated(outcome, b, count, decode64(b)),
                    outcome.fail("invalid_padding"),
                ),
            )

        return let(each(a, flag("valid"), check), finish)

    return choose(eq(["rem", size, 4], 0), let(pad, validate), outcome.fail("invalid_length"))


def valid_utf8(source):
    # The first continuation after E0, ED, F0 or F4 has a narrower domain.
    # This rejects overlong forms, surrogates and scalars above U+10FFFF.
    def state(left, low=0x80, high=0xBF):
        return ["record", {"left": left, "low": low, "high": high}]

    def step(pending, ch, _):
        left = field(pending, "left")
        first = choose(
            ["le", ch, 0x7F],
            state(0),
            choose(
                between(ch, 0xC2, 0xDF),
                state(1),
                choose(
                    between(ch, 0xE0, 0xEF),
                    state(2, choose(eq(ch, 0xE0), 0xA0, 0x80), choose(eq(ch, 0xED), 0x9F, 0xBF)),
                    choose(
                        between(ch, 0xF0, 0xF4),
                        state(
                            3, choose(eq(ch, 0xF0), 0x90, 0x80), choose(eq(ch, 0xF4), 0x8F, 0xBF)
                        ),
                        state(-1),
                    ),
                ),
            ),
        )
        tail = both(["gt", left, 0], between(ch, field(pending, "low"), field(pending, "high")))
        return choose(eq(left, 0), first, choose(tail, state(sub(left, 1)), state(-1)))

    return eq(field(each(source, state(0), step), "left"), 0)


def checked_encoding(p):
    digit = Result(I64, {"enum": ["invalid_digit"]})
    nibble = digit.check(
        is_hex_digit(a),
        choose(between(a, 48, 57), sub(a, 48), sub(["bit_or", a, 32], 87)),
        "invalid_digit",
    )
    p.replace(
        "hex_value",
        digit.type,
        nibble,
        "Decode an ASCII hexadecimal digit or report invalid_digit.",
        case([65], {"ok": 10}),
        case([48], {"ok": 0}),
        case([102], {"ok": 15}),
        case([71], {"error": "invalid_digit"}),
        ensures=eq(result, nibble),
    )
    # A legacy call requesting an owned return remains fail-stop. Never
    # substitute an empty owner when the input is malformed.
    p.reimplement(
        "hex_decode",
        guard(
            eq(["rem", length(a), 2], 0),
            build(BYTES, ["div", length(a), 2], lambda out: from_hex(out, checked=True)),
        ),
    )
    outcome = Result(I64, {"enum": ["odd_length", "invalid_digit", "insufficient_memory"]})
    p.replace(
        "hex_decode_checked",
        outcome.type,
        choose(
            eq(["rem", length(a), 2], 0),
            choose(
                each(a, True, lambda valid, ch, _: both(valid, is_hex_digit(ch))),
                append_validated(outcome, b, ["div", length(a), 2], from_hex(b, checked=True)),
                outcome.fail("invalid_digit"),
            ),
            outcome.fail("odd_length"),
        ),
        "Append decoded hexadecimal bytes and return the count. Leave output intact on failure.",
        case(["00aBff", binary("")], {"ok": 3}),
        case(["", binary("x")], {"ok": 0}),
        case(["abc", binary("")], {"error": "odd_length"}),
        case(["ff0Ｆ", binary("")], {"error": "invalid_digit"}),
        params=[view(TEXT), exclusive(BYTES)],
        semantic={"terms": ["checked", "hexadecimal", "decoder", "validation"]},
    )
    b64 = Result(
        I64, {"enum": ["invalid_length", "invalid_digit", "invalid_padding", "insufficient_memory"]}
    )
    p.memory(
        "base64_decode_checked",
        [view(TEXT), exclusive(BYTES)],
        b64.type,
        checked_base64(b64),
        "Append canonical padded Base64 bytes and return the count. Leave output intact on failure.",
        case(["", binary("")], {"ok": 0}),
        case(["Zg==", binary("")], {"ok": 1}),
        case(["Zm8=", binary("")], {"ok": 2}),
        case(["Zm9v", binary("a")], {"ok": 3}),
        case(["xxx", binary("")], {"error": "invalid_length"}),
        case(["!xxx", binary("")], {"error": "invalid_digit"}),
        case(["Zg=x", binary("")], {"error": "invalid_padding"}),
        case(["Zh==", binary("")], {"error": "invalid_padding"}),
        case(["Zm9=", binary("")], {"error": "invalid_padding"}),
    )
    utf8 = Result(I64, {"enum": ["invalid_utf8", "insufficient_memory"]})
    p.memory(
        "utf8_decode_checked",
        [view(BYTES), exclusive(TEXT)],
        utf8.type,
        choose(
            valid_utf8(a),
            try_alloc(
                ["utf8", a],
                lambda text: utf8.check(
                    ["try_extend", b, text], length(text), "insufficient_memory"
                ),
                utf8.fail("insufficient_memory"),
            ),
            utf8.fail("invalid_utf8"),
        ),
        "Append strict UTF-8 text and return its scalar count. Leave output intact on failure.",
        case([binary(""), "x"], {"ok": 0}),
        case([binary("\0A¢水🦊\U0010ffff"), ""], {"ok": 6}),
        *(
            case([binary(bytes.fromhex(bad)), ""], {"error": "invalid_utf8"})
            for bad in ["80", "c0af", "eda080", "e09f80", "f08fbfbf", "f4908080", "f09f"]
        ),
    )


def byte_base64(p):
    """Add the 3.1 codec while leaving earlier package recipes intact."""
    p.reimplement("base64_encode", ["base64_encode", TEXT, a])
    p.reimplement("base64_decode", ["base64_decode", a])
    data = view(BYTES)
    metadata = {
        "properties": ["standard_alphabet", "padding_required", "canonical_pad_bits"],
        "terms": ["base64", "binary", "canonical padded"],
    }
    vectors = ((b"", b""), (b"f", b"Zg=="), (b"fo", b"Zm8="),
               (b"foo", b"Zm9v"), (b"\xfb\xff\0", b"+/8A"))
    p.memory(
        "base64_encode_bytes", [data], BYTES, ["base64_encode", BYTES, a],
        "Encode bytes as canonical standard padded Base64 bytes.",
        *(case([binary(raw)], binary(encoded)) for raw, encoded in vectors),
        semantic=metadata,
    )
    p.memory(
        "base64_decode_bytes", [data], BYTES, ["base64_decode", a],
        "Decode canonical standard padded Base64 bytes. Trap on invalid input.",
        *(case([binary(encoded)], binary(raw)) for raw, encoded in vectors),
        semantic=metadata,
    )
    outcome = Result(
        I64, {"enum": ["invalid_length", "invalid_digit", "invalid_padding", "insufficient_memory"]}
    )

    checked = ["base64_decode_into", b, a]
    p.reimplement("base64_decode_checked", checked)
    p.memory(
        "base64_decode_bytes_checked", [data, exclusive(BYTES)], outcome.type, checked,
        "Append decoded standard Base64 bytes and return their count. Leave output intact on failure.",
        *(case([binary(encoded), binary(b"!")], {"ok": len(raw)}) for raw, encoded in vectors),
        case([binary(b"xxx"), binary(b"!")], {"error": "invalid_length"}),
        case([binary(b"A!AA"), binary(b"!")], {"error": "invalid_digit"}),
        case([binary(b"Zg=x"), binary(b"!")], {"error": "invalid_padding"}),
        case([binary(b"Zh=="), binary(b"!")], {"error": "invalid_padding"}),
        semantic=metadata,
    )
