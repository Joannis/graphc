"""Integer utilities, floating statistics and Unix nanosecond arithmetic."""

from .graph import (
    I64,
    MAX,
    MIN,
    NUMBERS,
    Package,
    a,
    add,
    at,
    b,
    between,
    both,
    c,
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
    prop,
    result,
    sub,
    view,
)


def can_add(x, y):
    return choose(["ge", x, 0], ["le", y, sub(MAX, x)], ["ge", y, sub(MIN, x)])


def can_subtract(x, y):
    return choose(["ge", y, 0], ["ge", x, add(MIN, y)], ["le", x, add(MAX, y)])


def checked_add(x, y):
    return guard(can_add(x, y), add(x, y))


def gcd():
    # Keep both operands nonpositive so the magnitude of INT64_MIN fits.
    # A divisor of -1 terminates before the signed remainder guard.
    def neg(x):
        return choose(["gt", x, 0], sub(0, x), x)

    def pair(x, y):
        return ["record", {"x": x, "y": y}]

    def step(state, _):
        x, y = field(state, "x"), field(state, "y")
        rem = choose(eq(y, -1), 0, ["rem", x, y])
        return choose(eq(y, 0), state, pair(y, rem))

    # Consecutive Fibonacci numbers bound Euclid's worst case on 64-bit inputs.
    return let(
        fold(93, pair(neg(a), neg(b)), step, 93),
        lambda s: guard(
            both(eq(field(s, "y"), 0), ["ne", field(s, "x"), MIN]), sub(0, field(s, "x"))
        ),
    )


def variance():
    def state(mean, m2):
        return ["record", {"mean": mean, "m2": m2}]

    def step(s, n, i):
        x = ["cast", "f64", n]
        delta = sub(x, field(s, "mean"))
        mean = add(field(s, "mean"), ["div", delta, ["cast", "f64", add(i, 1)]])
        return let(mean, lambda m: state(m, add(field(s, "m2"), mul(delta, sub(x, m)))))

    total = field(each(a, state(0.0, 0.0), step), "m2")
    return guard(["gt", length(a), 0], ["div", total, ["cast", "f64", length(a)]])


def math_package():
    p = Package("math")
    for name, op, expected in (("min", "le", -5), ("max", "ge", 9)):
        law = both([op, result, a], [op, result, b], either(eq(result, a), eq(result, b)))
        p.add(
            name,
            [I64, I64],
            I64,
            choose([op, a, b], a, b),
            f"Return the {name}imum of two signed integers.",
            case([-5, 9], expected),
            prop(law),
            ensures=law,
        )
        p.memory(
            name + "_of",
            [view(NUMBERS)],
            I64,
            each(a, at(a, 0), lambda acc, x, _, op=op: choose([op, acc, x], acc, x)),
            f"Return the {name}imum element of a nonempty vector.",
            case([[-1, -5, 2, 9, 3]], expected),
            requires=["gt", length(a), 0],
        )
    p.add(
        "abs",
        [I64],
        I64,
        guard(["ne", a, MIN], choose(["lt", a, 0], sub(0, a), a)),
        "Return the magnitude, rejecting an unrepresentable result.",
        case([-83], 83),
        case([0], 0),
        requires=["ne", a, MIN],
        ensures=both(["ge", result, 0], either(eq(result, a), eq(result, sub(0, a)))),
    )
    p.add(
        "clamp",
        [I64] * 3,
        I64,
        guard(["le", b, c], choose(["lt", a, b], b, choose(["gt", a, c], c, a))),
        "Clamp a value to an inclusive ordered interval.",
        case([16, -5, 10], 10),
        case([-10, -5, 1], -5),
        requires=["le", b, c],
        ensures=between(result, b, c),
    )
    p.add(
        "checked_add",
        [I64, I64],
        I64,
        checked_add(a, b),
        "Add two signed integers, rejecting overflow.",
        case([MIN, MAX], -1),
        requires=can_add(a, b),
        ensures=eq(result, add(a, b)),
        semantic={"challenges": [{"requires": True, "ensures": True}]},
    )
    p.add(
        "checked_sub",
        [I64, I64],
        I64,
        guard(can_subtract(a, b), sub(a, b)),
        "Subtract the second signed integer from the first, rejecting overflow.",
        case([-1, MAX], MIN),
        requires=can_subtract(a, b),
        ensures=eq(result, sub(a, b)),
    )
    p.add(
        "checked_mul",
        [I64, I64],
        I64,
        # Reject the one overflowing quotient before dividing to check the product.
        guard(
            either(["ne", a, -1], ["ne", b, MIN]),
            choose(eq(a, 0), 0, let(mul(a, b), lambda x: guard(eq(["div", x, a], b), x))),
        ),
        "Multiply two signed integers, rejecting overflow.",
        case([-3, -7], 21),
        case([0, MIN], 0),
    )
    p.add(
        "gcd",
        [I64, I64],
        I64,
        gcd(),
        "Return the nonnegative greatest common divisor if it fits. Two zeros yield zero.",
        case([MIN, -1], 1),
        case([48, -18], 6),
        case([0, 0], 0),
    )
    p.memory(
        "sum",
        [view(NUMBERS)],
        I64,
        each(a, 0, lambda total, x, _: checked_add(total, x)),
        "Sum in iteration order, rejecting any overflowing partial sum.",
        case([[5, -8, 4]], 1),
        case([[]], 0),
    )
    p.memory(
        "mean",
        [view(NUMBERS)],
        "f64",
        guard(
            ["gt", length(a), 0],
            ["div", ["cast", "f64", call("std.math.sum", a)], ["cast", "f64", length(a)]],
        ),
        "Divide the checked sum by the number of items in a nonempty vector.",
        case([[4, -1]], 1.5),
        requires=["gt", length(a), 0],
        semantic={
            "numeric": "binary64",
            "limitations": [
                "The i64 sum must fit. Conversions and division can round. No absolute error bound."
            ],
        },
    )
    p.memory(
        "variance",
        [view(NUMBERS)],
        "f64",
        variance(),
        "Compute the population variance of a nonempty vector in one pass.",
        case([[2, 4, 4, 4, 5, 5, 7, 9]], 4.0),
        case([[1]], 0.0),
        requires=["gt", length(a), 0],
        semantic={
            "numeric": "binary64",
            "limitations": [
                "Rounded one-pass update. Order affects rounding. No absolute error bound."
            ],
        },
    )
    return p


def time_package():
    p = Package("time", dependencies=["math"])
    second = 1_000_000_000
    floor, low = divmod(MIN, second)
    ceiling, high = divmod(MAX, second)
    for name, factor in (("seconds", second), ("milliseconds", 1_000_000), ("microseconds", 1_000)):
        p.add(
            name,
            [I64],
            I64,
            call("std.math.checked_mul", a, factor),
            f"Convert whole {name} to nanoseconds, rejecting overflow.",
            case([-5], -5 * factor),
        )
    rem = ["rem", a, second]
    p.add(
        "unix_seconds",
        [I64],
        I64,
        sub(["div", a, second], choose(["lt", rem, 0], 1, 0)),
        "Floor a Unix nanosecond timestamp to whole seconds.",
        case([-1], -1),
        case([MIN], floor),
        case([MAX], ceiling),
        ensures=eq(result, sub(["div", a, second], choose(["lt", rem, 0], 1, 0))),
    )
    p.add(
        "nanosecond",
        [I64],
        I64,
        choose(["lt", rem, 0], add(rem, second), rem),
        "Return the nonnegative fractional nanoseconds within a second.",
        case([-1], second - 1),
        case([MIN], low),
        prop(between(result, 0, second - 1)),
        ensures=eq(result, choose(["lt", rem, 0], add(rem, second), rem)),
    )
    valid = both(
        between(a, floor, ceiling),
        between(b, 0, second - 1),
        either(["ne", a, floor], ["ge", b, low]),
        either(["ne", a, ceiling], ["le", b, high]),
    )
    p.add(
        "from_unix",
        [I64, I64],
        I64,
        guard(valid, add(mul(a, second), b)),
        "Combine signed Unix seconds and a fraction in 0..999999999 into nanoseconds.",
        case([-1, second - 1], -1),
        case([floor, low], MIN),
        case([ceiling, high], MAX),
        requires=valid,
        ensures=eq(result, add(mul(a, second), b)),
    )
    p.add(
        "after",
        [I64, I64],
        I64,
        call("std.math.checked_add", a, b),
        "Add a duration to a timestamp in nanoseconds, rejecting overflow.",
        case([-10, 5], -5),
        requires=can_add(a, b),
        ensures=eq(result, add(a, b)),
        assumptions=("std.math.checked_add",),
    )
    p.add(
        "between",
        [I64, I64],
        I64,
        call("std.math.checked_sub", b, a),
        "Return the signed duration from start to end in nanoseconds.",
        case([3, -10], -13),
        requires=can_subtract(b, a),
        ensures=eq(result, sub(b, a)),
        assumptions=("std.math.checked_sub",),
    )
    name = "time.unix_ns"
    caps = {name: {"params": [], "result": I64}}
    value = 1735689600123456789
    p.add(
        "now_unix_ns",
        [],
        I64,
        ["external", name],
        "Read Unix nanoseconds through the time.unix_ns capability.",
        case(
            [],
            value,
            replay={
                "format": "graphc.replay/1",
                "capabilities": caps,
                "calls": [{"case": 0, "name": name, "args": [], "result": value}],
            },
        ),
        capabilities=caps,
    )
    return p
