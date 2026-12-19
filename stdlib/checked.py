"""Checked standard library releases. Older pinned source graphs are immutable."""

from .collections import binary_search
from .composition import decode, snapshot, validate_record
from .coverage import acc, count, in_prefix, j
from .encoding import checked_encoding
from .graph import (
    BOOL,
    I64,
    MAX,
    MIN,
    NUMBERS,
    TEXT,
    Result,
    a,
    add,
    append_validated,
    at,
    b,
    between,
    both,
    build,
    c,
    call,
    case,
    choose,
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
    mut,
    require_success,
    result,
    seq,
    sub,
    view,
)
from .http import checked_http
from .json import checked_parser, validate_user
from .json_lines import ingest, unescape
from .numeric import can_add, can_subtract, gcd, variance
from .services import checked_clock, checked_io
from .strings import find

ARITHMETIC = Result(I64, {"enum": ["overflow"]})
ABSENT = Result(I64, {"enum": ["not_found"]})


def generic_variant(p, source, name, doc):
    # The parametric proof fragment has no tagged carriers. Retain the proven
    # generic under an explicit domain or a prefix-count interpretation.
    original = p.functions[source]
    payload = original["payload"]
    interface = payload["interface"]
    p.add(
        name,
        interface["params"],
        interface["result"],
        payload["body"],
        doc,
        *original["tests"],
        effects=payload["effects"],
        **original["contract"],
    )
    p.functions[name]["generic"] = original["generic"]


def shared_count(p):
    outcome = Result(I64, {"enum": ["invalid_count", "capacity_exceeded"]})
    for name, op, maximum in (("after_retain", "add", 63), ("after_release", "sub", 64)):
        change = outcome.check(["le", a, maximum], [op, a, 1], "capacity_exceeded")
        body = choose(between(a, 1, 64), change, outcome.fail("invalid_count"))
        p.replace(
            name,
            outcome.type,
            body,
            f"Compute the shared ticket count {name.replace('_', ' ')} or report an invalid transition.",
            case([0], {"error": "invalid_count"}),
            case([1], {"ok": 2 if op == "add" else 0}),
            case([63], {"ok": 64 if op == "add" else 62}),
            case([64], {"error": "capacity_exceeded"} if op == "add" else {"ok": 63}),
            case([65], {"error": "invalid_count"}),
            ensures=eq(result, body),
        )


def arithmetic(p):
    # Each law covers the invalid domain as well as successful results.
    for name, valid, value, good, bad in (
        ("abs", ["ne", a, MIN], choose(["lt", a, 0], sub(0, a), a), ([-83], 83), [MIN]),
        ("checked_add", can_add(a, b), add(a, b), ([MIN, MAX], -1), [MAX, 1]),
        ("checked_sub", can_subtract(a, b), sub(a, b), ([-1, MAX], MIN), [MIN, 1]),
    ):
        body = ARITHMETIC.check(valid, value, "overflow")
        p.replace(
            name,
            ARITHMETIC.type,
            body,
            p.functions[name]["description"],
            case(good[0], {"ok": good[1]}),
            case(bad, {"error": "overflow"}),
            ensures=eq(result, body),
        )
    generic_variant(
        p,
        "clamp",
        "clamp_ordered",
        "Clamp within ordered bounds. The caller must establish low <= high.",
    )
    clamp = Result(I64, {"enum": ["invalid_interval"]})
    body = clamp.check(
        ["le", b, c], choose(["lt", a, b], b, choose(["gt", a, c], c, a)), "invalid_interval"
    )
    p.replace(
        "clamp",
        clamp.type,
        body,
        "Clamp to an inclusive interval or reject reversed bounds.",
        case([16, -5, 10], {"ok": 10}),
        case([-10, -5, 1], {"ok": -5}),
        case([1, 3, 0], {"error": "invalid_interval"}),
        ensures=eq(result, body),
    )
    # Avoid the sole undefined signed quotient before using division to
    # check the wrapping product. The zero factor short-circuits division.
    product = choose(
        eq(a, 0),
        ARITHMETIC.ok(0),
        choose(
            both(eq(a, -1), eq(b, MIN)),
            ARITHMETIC.fail("overflow"),
            let(mul(a, b), lambda x: ARITHMETIC.check(eq(["div", x, a], b), x, "overflow")),
        ),
    )
    p.replace(
        "checked_mul",
        ARITHMETIC.type,
        product,
        "Multiply signed integers or report overflow.",
        case([-3, -7], {"ok": 21}),
        case([0, MIN], {"ok": 0}),
        *(case(args, {"error": "overflow"}) for args in ([MIN, -1], [-1, MIN], [MAX, 2])),
    )
    divide = Result(I64, {"enum": ["division_by_zero", "overflow"]})
    body = choose(
        eq(b, 0),
        divide.fail("division_by_zero"),
        divide.check(either(["ne", a, MIN], ["ne", b, -1]), ["div", a, b], "overflow"),
    )
    p.replace(
        "divide",
        divide.type,
        body,
        "Truncate signed division, reporting zero divisors and overflow.",
        case([-7, 3], {"ok": -2}),
        case([MIN, 1], {"ok": MIN}),
        case([10, 0], {"error": "division_by_zero"}),
        case([MIN, -1], {"error": "overflow"}),
        ensures=eq(result, body),
    )
    # A gcd can exceed MAX only when its magnitude is exactly 2**63.
    overflow = either(
        both(eq(a, MIN), either(eq(b, MIN), eq(b, 0))),
        both(eq(b, MIN), eq(a, 0)),
    )
    p.replace(
        "gcd",
        ARITHMETIC.type,
        choose(overflow, ARITHMETIC.fail("overflow"), ARITHMETIC.ok(gcd())),
        "Return the nonnegative greatest common divisor if it fits. Two zeros yield zero.",
        case([MIN, -1], {"ok": 1}),
        case([48, -18], {"ok": 6}),
        case([0, 0], {"ok": 0}),
        *(case(args, {"error": "overflow"}) for args in ([0, MIN], [MIN, 0], [MIN, MIN])),
    )


def checked_extrema(p):
    outcome = Result(I64, {"enum": ["empty"]})
    empty = outcome.fail("empty")
    for name, op in (("min", "le"), ("max", "ge")):
        for index in (False, True):

            def value(answer):
                return at(a, ["unwrap", answer]) if index else ["unwrap", answer]

            def step(answer, item, i):
                fresh = outcome.ok(i if index else item)
                return choose(
                    ["is_ok", answer], choose([op, value(answer), item], answer, fresh), fresh
                )

            def law(answer, seen):
                present = both(
                    between(["unwrap", answer], 0, sub(seen, 1)) if index else True,
                    choose(eq(seen, 1), eq(value(answer), at(a, 0)), True),
                    choose(in_prefix(seen), [op, value(answer), at(a, j)], True),
                )
                return choose(
                    eq(seen, 0), eq(answer, empty), choose(["is_ok", answer], present, False)
                )

            label = name + ("_index" if index else "_of")
            p.replace(
                label,
                outcome.type,
                each(a, empty, step),
                f"Return the {name}imum {'position' if index else 'value'} or report empty input.",
                case([[]], {"error": "empty"}),
                case(
                    [[5, -2, 8, 8, -2]],
                    {"ok": ((1 if index else -2) if name == "min" else (2 if index else 8))},
                ),
                case([[MAX]], {"ok": 0 if index else MAX}),
                ensures=law(result, length(a)),
                invariant=law(acc, count),
                semantic={}
                if index
                else {
                    "limitations": [
                        "The proof establishes the bound and singleton case. Use the index for a witness."
                    ]
                },
            )


def statistics(p):
    def step(state, item, _):
        return choose(
            ["is_ok", state],
            call("std.math.checked_add", ["unwrap", state], item),
            state,
        )

    p.replace(
        "sum",
        ARITHMETIC.type,
        each(a, ARITHMETIC.ok(0), step),
        "Accumulate in iteration order, reporting the first overflowing partial sum.",
        case([[5, -8, 4]], {"ok": 1}),
        case([[]], {"ok": 0}),
        case([[MAX, 1, -2]], {"error": "overflow"}),
    )
    mean = Result("f64", {"enum": ["empty", "overflow"]})
    body = choose(
        eq(length(a), 0),
        mean.fail("empty"),
        let(
            call("std.math.sum", a),
            lambda total: mean.check(
                ["is_ok", total],
                ["div", ["cast", "f64", ["unwrap", total]], ["cast", "f64", length(a)]],
                "overflow",
            ),
        ),
    )
    p.replace(
        "mean",
        mean.type,
        body,
        "Divide the checked sum by the count. Reject empty inputs and partial-sum overflow.",
        case([[4, -1]], {"ok": 1.5}),
        case([[]], {"error": "empty"}),
        case([[MIN, -1, 1]], {"error": "overflow"}),
        semantic={
            "limitations": ["Binary64 conversions and division may round. No absolute error bound."]
        },
    )
    population = Result("f64", {"enum": ["empty"]})
    p.replace(
        "variance",
        population.type,
        population.check(["gt", length(a), 0], variance(), "empty"),
        "Compute one-pass population variance or report empty input.",
        case([[2, 4, 4, 4, 5, 5, 7, 9]], {"ok": 4.0}),
        case([[1]], {"ok": 0.0}),
        case([[]], {"error": "empty"}),
        semantic={"limitations": ["Order affects binary64 rounding. No absolute error bound."]},
    )


def checked_time(p):
    for name, unit in (("seconds", 10**9), ("milliseconds", 10**6), ("microseconds", 1000)):
        lo, hi = -((-MIN) // unit), MAX // unit
        body = ARITHMETIC.check(between(a, lo, hi), mul(a, unit), "overflow")
        p.replace(
            name,
            ARITHMETIC.type,
            body,
            p.functions[name]["description"],
            *(case([x], {"ok": x * unit}) for x in (lo, -5, 0, hi)),
            *(case([x], {"error": "overflow"}) for x in (lo - 1, hi + 1)),
            ensures=eq(result, body),
        )
    for name, op, x, y, valid, value, ok, bad in (
        ("after", "checked_add", a, b, can_add(a, b), add(a, b), ([-10, 5], -5), [MAX, 1]),
        ("between", "checked_sub", b, a, can_subtract(b, a), sub(b, a), ([3, -10], -13), [MIN, 0]),
    ):
        callee = "std.math." + op
        p.replace(
            name,
            ARITHMETIC.type,
            call(callee, x, y),
            p.functions[name]["description"],
            case(ok[0], {"ok": ok[1]}),
            case(bad, {"error": "overflow"}),
            ensures=eq(result, ARITHMETIC.check(valid, value, "overflow")),
            assumptions=(callee,),
        )
    stamp = Result(I64, {"enum": ["invalid_fraction", "overflow"]})
    body = choose(
        between(b, 0, 999999999),
        stamp.check(
            p.functions["from_unix"]["contract"]["requires"], add(mul(a, 10**9), b), "overflow"
        ),
        stamp.fail("invalid_fraction"),
    )
    p.replace(
        "from_unix",
        stamp.type,
        body,
        "Combine Unix seconds and fractional nanoseconds or report a range error.",
        *(case(list(divmod(x, 10**9)), {"ok": x}) for x in (MIN, -1, 0, MAX)),
        case([0, -1], {"error": "invalid_fraction"}),
        case([0, 10**9], {"error": "invalid_fraction"}),
        case([MAX, 0], {"error": "overflow"}),
        ensures=eq(result, body),
    )
    checked_clock(p)


def first_match(p, name, hit, outcome, missing, description, *examples):
    def step(state, item, i):
        return choose(["is_ok", state], state, choose(hit(item), outcome.ok(i), state))

    def law(state, seen):
        position = ["unwrap", state]
        return both(
            choose(
                ["is_ok", state],
                both(between(position, 0, sub(seen, 1)), hit(at(a, position))),
                eq(state, outcome.fail(missing)),
            ),
            choose(
                in_prefix(choose(["is_ok", state], position, seen)), ["not", hit(at(a, j))], True
            ),
        )

    p.replace(
        name,
        outcome.type,
        each(a, outcome.fail(missing), step),
        description,
        *(
            case(args, {"ok": index} if index is not None else {"error": missing})
            for args, index in examples
        ),
        ensures=law(result, length(a)),
        invariant=law(acc, count),
    )


def checked_collections(p):
    first_match(
        p,
        "index_of",
        lambda item: eq(item, b),
        ABSENT,
        "not_found",
        "Find the first occurrence of an integer or report not_found.",
        ([[8, 3, 5, 3], 3], 1),
        (([], 1), None),
        (([3], 3), 0),
        (([2], 3), None),
    )
    generic_variant(
        p,
        "first_below",
        "prefix_at_least",
        "Count the leading elements at least as large as the threshold.",
    )
    first_match(
        p,
        "first_below",
        lambda item: ["lt", item, b],
        ABSENT,
        "not_found",
        "Locate the first element below a threshold or report not_found.",
        (([7, 6, 3, 5], 5), 2),
        (([], 0), None),
        (([2, 4, 5], 2), None),
    )
    ordered = Result(I64, {"enum": ["unsorted"]})
    p.replace(
        "lower_bound",
        ordered.type,
        ordered.check(call("std.collections.is_sorted", a), binary_search(), "unsorted"),
        "Validate nondecreasing order, then return the lower insertion position in 0..length.",
        case([[1, 4, 4, 9], 4], {"ok": 1}),
        case([[7, 8], 9], {"ok": 2}),
        case([[], 2], {"ok": 0}),
        case([[3, 1], 2], {"error": "unsorted"}),
    )
    p.reimplement(
        "scale",
        build(
            NUMBERS,
            length(a),
            lambda out: each(
                a,
                0,
                lambda _, item, i: [
                    "push",
                    out,
                    require_success(call("std.math.checked_mul", item, b)),
                ],
            ),
        ),
    )
    scaled = Result(I64, {"enum": ["overflow", "insufficient_memory"]})
    fits = each(
        a,
        True,
        lambda valid, item, i: choose(
            valid, ["is_ok", call("std.math.checked_mul", item, b)], False
        ),
    )
    p.memory(
        "scale_checked",
        [view(NUMBERS), I64, exclusive(NUMBERS)],
        scaled.type,
        choose(
            fits,
            append_validated(
                scaled, c, length(a), each(a, 0, lambda _, item, i: ["push", c, mul(item, b)])
            ),
            scaled.fail("overflow"),
        ),
        "Append signed products. Leave output intact on any overflow or reservation failure.",
        case([[1, -3, 0], -2, [10]], {"ok": 3}),
        case([[0, MAX], 2, []], {"error": "overflow"}),
        case([[], MAX, []], {"ok": 0}),
    )
    retained = Result(I64, {"enum": ["invalid_interval", "insufficient_memory"]})
    matches = each(a, 0, lambda n, item, _: choose(between(item, b, c), add(n, 1), n))
    copy = each(a, 0, lambda n, item, _: choose(between(item, b, c), ["push", d, item], n))
    p.memory(
        "filter_range_checked",
        [view(NUMBERS), I64, I64, exclusive(NUMBERS)],
        retained.type,
        choose(
            ["le", b, c],
            append_validated(retained, d, matches, copy),
            retained.fail("invalid_interval"),
        ),
        "Append items in an inclusive interval in order. Leave output intact on failure.",
        case([[1, -3, 0], -3, 0, [10]], {"ok": 2}),
        case([[2], 3, 4, []], {"ok": 0}),
        case([[], 3, 2, []], {"error": "invalid_interval"}),
    )
    order = Result(I64, {"enum": ["invalid_index"]})
    p.replace(
        "sort_group",
        order.type,
        order.check(
            between(b, 0, sub(length(a), 1)),
            mut(field(at(a, b), "value"), lambda values: ["sort", values]),
            "invalid_index",
        ),
        "Sort the values at a valid group index and report the group length.",
        case([[{"key": "z", "value": [4, 1]}], 0], {"ok": 2}),
        case([[], 0], {"error": "invalid_index"}),
    )
    p.reimplement(
        "sort_groups",
        seq(
            mut(
                a,
                lambda groups: fold(
                    call("std.collections.sort_keys", groups),
                    0,
                    lambda _, i: require_success(call("std.collections.sort_group", groups, i)),
                ),
            ),
            ["move", a],
        ),
    )
    append = mut(["get", a, b], lambda items: ["push", items, c])
    fresh = build(NUMBERS, 1, lambda items: ["push", items, c])
    p.replace(
        "group_push",
        I64,
        choose(
            ["contains", a, b],
            let(append, lambda n: seq(["drop", b], n)),
            guard(["insert", a, ["move", b], fresh], 1),
        ),
        "Append a value under an owned string key. Return the resulting group length.",
        case([[], "a", 9], 1),
        case([[{"key": "a", "value": [1]}], "a", 4], 2),
    )


def checked_decimal(p, json):
    value = Result(I64, {"enum": ["invalid_syntax", "overflow"]})
    invalid = value.fail("invalid_syntax")

    def parse(negative):
        start = choose(negative, 1, 0)
        size = sub(length(a), start)

        def step(state, index):
            def accumulate(total, digit):
                floor = -922337203685477580
                fits = either(
                    ["gt", total, floor],
                    both(eq(total, floor), ["le", digit, choose(negative, 8, 7)]),
                )
                return choose(
                    between(digit, 0, 9),
                    value.check(fits, sub(mul(total, 10), digit), "overflow"),
                    invalid,
                )

            return choose(
                ["is_ok", state],
                let(sub(at(a, add(start, index)), 48), lambda n: accumulate(["unwrap", state], n)),
                state,
            )

        def finish(state):
            return choose(
                ["is_ok", state],
                value.ok(mul(choose(negative, 1, -1), ["unwrap", state])),
                state,
            )

        digits = let(fold(size, value.ok(0), step, 19), finish)
        if json:
            digits = choose(both(["gt", size, 1], eq(at(a, start), 48)), invalid, digits)
        return choose(between(size, 1, 19), digits, invalid)

    p.replace(
        "parse_i64",
        value.type,
        choose(eq(length(a), 0), invalid, let(eq(at(a, 0), 45), parse)),
        "Parse a JSON integer token into signed i64, rejecting leading zeros, fractions and exponents."
        if json
        else "Parse an optional minus and 1 to 19 decimal digits. Report invalid syntax or overflow.",
        *(case([str(n)], {"ok": n}) for n in (MIN, -45, 0, 1, MAX)),
        case(["-0"], {"ok": 0}),
        case(["07"], {"error": "invalid_syntax"} if json else {"ok": 7}),
        *(case([s], {"error": "invalid_syntax"}) for s in ("", "-", "+1", "3.0", "1e2", "٢")),
        *(case([str(n)], {"error": "overflow"}) for n in (MIN - 1, MAX + 1)),
    )


def checked_strings(p):
    decode(p, checked=True)
    span = Result(I64, {"enum": ["invalid_range", "insufficient_memory"]})
    p.memory(
        "substring_checked",
        [view(TEXT), I64, I64, exclusive(TEXT)],
        span.type,
        choose(
            both(between(b, 0, length(a)), between(c, 0, sub(length(a), b))),
            span.check(["try_extend", d, ["slice", a, b, c]], c, "insufficient_memory"),
            span.fail("invalid_range"),
        ),
        "Append a substring by start offset and scalar count. Leave output intact on failure.",
        case(["a🦊e", 1, 1, ""], {"ok": 1}),
        case(["a", 1, 0, "x"], {"ok": 0}),
        case(["a", 1, MAX, ""], {"error": "invalid_range"}),
        case(["a", -1, 1, ""], {"error": "invalid_range"}),
    )
    p.replace(
        "find",
        ABSENT.type,
        find(ABSENT),
        "Find the first scalar offset of a substring in linear time or report not_found.",
        case(["🦊aaaaab", "aaab"], {"ok": 3}),
        case(["", ""], {"ok": 0}),
        case(["aba", "bb"], {"error": "not_found"}),
        case(["", "a"], {"error": "not_found"}),
    )
    checked_decimal(p, json=False)


def checked_json(p):
    checked_parser(p)
    p.reimplement("unescape", unescape(checked=True))
    validate_record(p)
    checked_decimal(p, json=True)
    p.reimplement("validate_user", validate_user(checked_integer=True))

    def matches(word):
        return choose(
            eq(length(a), len(word)),
            both(*(eq(at(a, i), ord(ch)) for i, ch in enumerate(word))),
            False,
        )

    parsed = Result(BOOL, {"enum": ["invalid_syntax"]})
    p.replace(
        "parse_bool",
        parsed.type,
        choose(
            matches("true"),
            parsed.ok(True),
            parsed.check(matches("false"), False, "invalid_syntax"),
        ),
        "Parse exactly true or false. Invalid syntax is distinct from a false Boolean.",
        case(["true"], {"ok": True}),
        case(["false"], {"ok": False}),
        case(["False"], {"error": "invalid_syntax"}),
        case([""], {"error": "invalid_syntax"}),
    )
    # The internal row functions now return the new length of the modified group.
    for name in ("key_first", "value_first", "row"):
        p.functions[name]["tests"] = tuple(
            test | {"expected": 1} for test in p.functions[name]["tests"]
        )
    p.replace(
        "ingest_groups",
        I64,
        seq(ingest(), length(a)),
        "Group key and i64 value rows from a line-aligned input page. Return the total distinct key count.",
        *(test | {"expected": 1} for test in p.functions["ingest_groups"]["tests"]),
        case([[]], 0, input=""),
    )


def checked_release(package):
    package.manifest["version"] = "3.0.0"
    package.manifest["dependencies"] = dict.fromkeys(package.manifest["dependencies"], "^3.0.0")
    if package.name == "std.math":
        arithmetic(package)
        checked_extrema(package)
        statistics(package)
    elif package.name == "std.collections":
        checked_collections(package)
    elif package.name == "std.string":
        checked_strings(package)
    elif package.name == "std.io":
        snapshot(package, checked=True)
        checked_io(package)
    elif package.name == "std.time":
        checked_time(package)
    elif package.name == "std.encoding":
        checked_encoding(package)
    elif package.name == "std.json":
        checked_json(package)
    elif package.name == "std.http":
        checked_http(package)
    elif package.name == "std.resource":
        shared_count(package)
    elif package.name == "std.testing":
        first_match(
            package,
            "first_failure",
            lambda ok: ["not", ok],
            Result(I64, {"enum": ["all_passed"]}),
            "all_passed",
            "Find the first failing property case or report all_passed.",
            (([True, False, False],), 1),
            (([],), None),
            (([True, True],), None),
        )
    for name, fn in package.functions.items():
        if fn["public"] and name + "_checked" in package.functions:
            fn["semantic"].setdefault("limitations", []).append(
                f"This owner-returning form fails the invocation on error. Use "
                f"{package.name}.{name}_checked with a mutable output for recovery."
            )
    return package
