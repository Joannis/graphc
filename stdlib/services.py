"""Explicit stream and file capabilities, assertions and property helpers."""

from .graph import (
    BOOL,
    BYTES,
    I64,
    MAX,
    NUMBERS,
    TEXT,
    Package,
    a,
    add,
    at,
    b,
    between,
    binary,
    both,
    build,
    c,
    call,
    case,
    choose,
    copy,
    each,
    eq,
    exclusive,
    fold,
    guard,
    length,
    let,
    mul,
    prop,
    result,
    seq,
    sub,
    view,
)

BLOCK = 32
CHUNK = {"vector": "u8", "capacity": BLOCK}
READ = {"io.read_at": {"params": [I64, I64], "result": CHUNK}}
WRITE = {"io.write_at": {"params": [I64, CHUNK], "result": I64}}


def replay(capabilities, *calls):
    return {
        "format": "graphc.replay/1",
        "capabilities": capabilities,
        "calls": [
            {"case": 0, "name": next(iter(capabilities)), "args": args, "result": value}
            for args, value in calls
        ],
    }


def valid_range(count):
    return both(between(count, 0, 256 * BLOCK), between(a, 0, sub(MAX, count)))


def blocks(count, step):
    def iteration(n, i):
        pos = mul(i, BLOCK)
        remaining = sub(count, pos)
        size = choose(["lt", remaining, BLOCK], remaining, BLOCK)
        # A short read ends the file. Do not make any more calls after EOF.
        return choose(eq(n, pos), step(pos, size), n)

    return guard(valid_range(count), fold(["div", add(count, BLOCK - 1), BLOCK], 0, iteration, 256))


def read_at():
    def fill(out):
        def step(pos, size):
            chunk = ["external", "io.read_at", add(a, pos), size]
            return let(
                chunk,
                lambda data: guard(
                    ["le", length(data), size],
                    seq(
                        fold(
                            length(data),
                            0,
                            lambda _, i: ["push", out, ["cast", I64, at(data, i)]],
                            BLOCK,
                        ),
                        length(out),
                    ),
                ),
            )

        return blocks(b, step)

    return build(BYTES, 0, fill)


def write_at():
    def step(pos, size):
        data = fold(
            size,
            ["vector", "u8", BLOCK],
            lambda buf, i: ["append", buf, ["cast", "u8", at(b, add(pos, i))]],
            BLOCK,
        )
        written = ["external", "io.write_at", add(a, pos), data]
        return guard(eq(written, size), add(pos, size))

    return blocks(length(b), step)


def io_package():
    p = Package("io", dependencies=["encoding"])
    p.add(
        "page_size",
        [],
        I64,
        ["input_length"],
        "Return the exact byte count of the current immutable input page.",
        case([], 4, input="🍊"),
        case([], 0, input=""),
        effects=["input"],
        ensures=eq(result, ["input_length"]),
    )
    p.memory(
        "read_all",
        [],
        BYTES,
        copy(BYTES, ["input_view"]),
        "Copy the current immutable input page into owned bytes.",
        case([], binary(b"\x00\xff"), input=b"\x00\xff"),
        effects=["input"],
    )
    p.memory(
        "read_text",
        [],
        TEXT,
        call("std.encoding.utf8_decode", ["input_view"]),
        "Read the current input page as strict UTF-8.",
        case([], "🍊", input="🍊"),
        effects=["input"],
    )
    p.memory(
        "write",
        [view(BYTES)],
        I64,
        ["emit_bytes", a],
        "Write bytes to staged output and return the byte count.",
        case([binary(b"\xff")], 1, output=b"\xff"),
        effects=["output"],
    )
    p.memory(
        "write_text",
        [view(TEXT)],
        I64,
        ["emit_bytes", a],
        "Write UTF-8 text to staged output and return the byte count.",
        case(["🦊"], 4, output="🦊"),
        effects=["output"],
    )
    p.memory(
        "copy_stream",
        [exclusive(BYTES), I64, BOOL],
        BOOL,
        choose(c, False, seq(call("std.io.write", ["input_view"]), True)),
        "Stream input to staged output with an empty bytes state. Stop at EOF.",
        case([binary(""), 0, False], True, input=b"A\x00", output=b"A\x00"),
        case([binary(""), 0, True], False, input="", output=""),
        effects=["input", "output"],
    )
    data = bytes(range(33))
    p.memory(
        "read_at",
        [I64, I64],
        BYTES,
        read_at(),
        "Read up to 8192 bytes at an offset using io.read_at. A short block means EOF.",
        case(
            [4, 70], binary(data), replay=replay(READ, ([4, 32], list(data[:32])), ([36, 32], [32]))
        ),
        capabilities=READ,
        requires=valid_range(b),
        semantic={
            "limitations": [
                "A short provider read ends the operation. File contents may change between blocks."
            ]
        },
    )
    p.memory(
        "write_at",
        [I64, view(BYTES)],
        I64,
        write_at(),
        "Write up to 8192 bytes at an offset using io.write_at. Reject short writes.",
        case(
            [7, binary(data)], 33, replay=replay(WRITE, ([7, list(data[:32])], 32), ([39, [32]], 1))
        ),
        capabilities=WRITE,
        requires=valid_range(length(b)),
        semantic={
            "limitations": ["A short provider write fails. Earlier writes may already be visible."]
        },
    )
    return p


def samples():
    # Deterministic, wrapping integer sequence for repeatable test cases.
    def fill(out):
        def step(previous, _):
            nxt = add(mul(previous, 6364136223846793005), 1442695040888963407)
            return let(nxt, lambda x: seq(["push", out, x], x))

        return fold(b, a, step, 4096)

    return guard(between(b, 0, 4096), build(NUMBERS, b, fill))


def testing_package():
    p = Package("testing", dependencies=["collections", "string"])
    p.add(
        "assert_true",
        [BOOL],
        BOOL,
        guard(a),
        "Fail an assertion if the supplied predicate is false.",
        case([True], True),
        requires=a,
        ensures=result,
    )
    p.add(
        "assert_eq",
        [I64, I64],
        BOOL,
        guard(eq(a, b)),
        "Assert equality of signed integers.",
        case([-25, -25], True),
        requires=eq(a, b),
        ensures=result,
    )
    error = choose(["ge", a, b], sub(a, b), sub(b, a))
    p.add(
        "assert_close",
        ["f64"] * 3,
        BOOL,
        guard(both(["ge", c, 0.0], ["le", error, c])),
        "Assert that the absolute difference is within a nonnegative tolerance.",
        case([0.3, 0.25, 0.1], True),
    )
    p.memory(
        "assert_text",
        [view(TEXT), view(TEXT)],
        BOOL,
        guard(call("std.string.equal", a, b)),
        "Assert exact Unicode scalar equality.",
        case(["🍎", "🍎"], True),
    )
    p.memory(
        "assert_bytes",
        [view(BYTES), view(BYTES)],
        BOOL,
        guard(
            eq(length(a), length(b)), each(a, True, lambda _, value, i: guard(eq(value, at(b, i))))
        ),
        "Assert exact byte equality.",
        case([binary(b"\xff"), binary(b"\xff")], True),
    )
    p.memory(
        "assert_sorted",
        [view(NUMBERS)],
        BOOL,
        guard(call("std.collections.is_sorted", a)),
        "Assert nondecreasing order.",
        case([[1, 2, 2]], True),
    )
    p.memory(
        "samples",
        [I64, I64],
        NUMBERS,
        samples(),
        "Generate up to 4096 repeatable signed test inputs from a seed.",
        case([0, 2], [1442695040888963407, 1876011003808476466]),
        case([42, 0], []),
        requires=between(b, 0, 4096),
    )
    p.memory(
        "first_failure",
        [view({"vector": BOOL})],
        I64,
        each(a, -1, lambda failed, ok, i: choose(both(eq(failed, -1), ["not", ok]), i, failed)),
        "Find the first failing property case or return -1 if all passed.",
        case([[True, False, False]], 1),
        case([[]], -1),
        prop(choose(eq(result, -1), True, ["not", at(a, result)])),
    )
    return p
