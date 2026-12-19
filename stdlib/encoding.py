"""Strict UTF-8, hexadecimal and padded Base64 with canonical trailing bits."""

from .graph import (
    BYTES,
    I64,
    TEXT,
    Package,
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
    fold,
    guard,
    length,
    let,
    mul,
    mut,
    result,
    seq,
    sub,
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


def from_hex(out):
    def digit(i):
        return call("std.encoding.hex_value", at(a, i))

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


def decode64():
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
