"""Algorithms over vectors, sets and nested maps using ordinary loans."""

from .graph import (
    BOOL,
    GROUPS,
    I64,
    NUMBERS,
    TEXT,
    Package,
    a,
    add,
    at,
    b,
    between,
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
    field,
    fold,
    guard,
    length,
    let,
    mut,
    prop,
    result,
    seq,
    sub,
    view,
)
from .specializations import ORDER


def group_push():
    # Keep the original key on a hit. Only the new vector grows.
    append = mut(["get", a, b], lambda items: ["push", items, c])
    fresh = build(NUMBERS, 1, lambda items: ["push", items, c])
    return choose(
        ["contains", a, b], seq(append, ["drop", b]), guard(["insert", a, ["move", b], fresh], 0)
    )


def binary_search():
    def bounds(lo, hi):
        return ["record", {"lo": lo, "hi": hi}]

    def narrow(state, _):
        lo, hi = field(state, "lo"), field(state, "hi")
        return choose(
            eq(lo, hi),
            state,
            let(
                ["div", add(lo, hi), 2],
                lambda mid: choose(["lt", at(a, mid), b], bounds(add(mid, 1), hi), bounds(lo, mid)),
            ),
        )

    # Even a full arena cannot contain 2**25 i64 elements.
    return field(fold(25, bounds(0, length(a)), narrow, 25), "lo")


def unique():
    def fill(seen, out):
        return each(a, 0, lambda n, item, _: choose(["insert", seen, item], ["push", out, item], n))

    return let(
        ["alloc", {"set": I64}, 0],
        lambda keys: build(NUMBERS, 0, lambda out: mut(keys, lambda s: fill(s, out))),
    )


def collections_package():
    p = Package("collections", dependencies=["math"])
    numbers = view(NUMBERS)
    p.memory(
        "index_of",
        [numbers, I64],
        I64,
        each(a, -1, lambda found, x, i: choose(both(eq(found, -1), eq(x, b)), i, found)),
        "Find the first occurrence of an integer or return -1.",
        case([[8, 3, 5, 3], 3], 1),
        case([[], 1], -1),
    )
    p.memory(
        "lower_bound",
        [numbers, I64],
        I64,
        binary_search(),
        "Return the first index with value at least the needle, or the sorted vector's length.",
        case([[1, 4, 4, 9], 4], 1),
        case([[7, 8], 9], 2),
        case([[], 2], 0),
    )
    p.memory(
        "filter_range",
        [numbers, I64, I64],
        NUMBERS,
        guard(
            ["le", b, c],
            build(
                NUMBERS,
                0,
                lambda out: each(
                    a, 0, lambda n, item, _: choose(between(item, b, c), ["push", out, item], n)
                ),
            ),
        ),
        "Keep the items inside an inclusive ordered interval in their original order.",
        case([[5, -4, 1, 3, 8], 1, 5], [5, 1, 3]),
        case([[], 1, 2], []),
        requires=["le", b, c],
    )
    p.memory(
        "scale",
        [numbers, I64],
        NUMBERS,
        build(
            NUMBERS,
            length(a),
            lambda out: each(
                a, 0, lambda _, item, i: ["push", out, call("std.math.checked_mul", item, b)]
            ),
        ),
        "Multiply each element by a signed factor, rejecting overflow.",
        case([[3, -2, 0], -2], [-6, 4, 0]),
    )
    p.memory(
        "reverse",
        [numbers],
        NUMBERS,
        build(
            NUMBERS,
            length(a),
            lambda out: fold(
                length(a), 0, lambda _, i: ["push", out, at(a, sub(sub(length(a), i), 1))]
            ),
        ),
        "Return a reversed copy.",
        case([[0, -3, 10]], [10, -3, 0]),
        prop(eq(length(result), length(a))),
    )
    p.memory(
        "unique",
        [numbers],
        NUMBERS,
        unique(),
        "Keep each distinct integer once, in order of first appearance.",
        case([[3, -1, 3, 8, 8, -1]], [3, -1, 8]),
        case([[]], []),
    )
    p.memory(
        "is_sorted",
        [numbers],
        BOOL,
        each(a, True, lambda ok, x, i: choose(eq(i, 0), ok, both(ok, ["le", at(a, sub(i, 1)), x]))),
        "Check nondecreasing order.",
        case([[1, 1, 2]], True),
        case([[7, 2]], False),
    )
    p.memory(
        "sort",
        [NUMBERS],
        NUMBERS,
        seq(mut(a, lambda items: ["sort", items]), ["move", a]),
        "Sort an owned vector in place and return it in ascending order.",
        case([[4, 2, 0, 2]], [0, 2, 2, 4]),
        case([[]], []),
        prop(eq(length(result), length(a))),
        semantic=ORDER
        | {
            "strategy": "heapsort",
            "constraints": {"in_place": True, "order": "ascending"},
            "estimates": {"worst_case_time": "O(n log n)"},
            "limitations": ["Unstable on ties. The unbounded vector permutation is not proved."],
        },
    )
    p.memory(
        "group_push",
        [exclusive(GROUPS), TEXT, I64],
        I64,
        group_push(),
        "Append a value under an owned string key. Return zero on success.",
        case([[], "a", 9], 0),
        case([[{"key": "a", "value": [1]}], "a", 4], 0),
    )
    row = {"record": {"key": TEXT, "value": I64}}
    groups = build(
        GROUPS,
        0,
        lambda out: each(
            a,
            0,
            lambda _, item, i: call(
                "std.collections.group_push",
                out,
                copy(TEXT, field(item, "key")),
                field(item, "value"),
            ),
        ),
    )
    data = [{"key": "z", "value": 4}, {"key": "α", "value": 2}, {"key": "z", "value": 1}]
    expected = [{"key": "z", "value": [4, 1]}, {"key": "α", "value": [2]}]
    p.memory(
        "group_by_key",
        [view({"vector": row})],
        GROUPS,
        groups,
        "Group string and integer records by key, preserving encounter order.",
        case([data], expected),
        case([[]], []),
    )
    p.memory(
        "sort_keys",
        [exclusive(GROUPS)],
        I64,
        ["sort", a],
        "Sort groups by Unicode scalar order in place and return the group count.",
        case([expected], 2),
    )
    p.memory(
        "sort_group",
        [exclusive(GROUPS), I64],
        I64,
        mut(field(at(a, b), "value"), lambda values: ["sort", values]),
        "Sort the values of the group at a dense index in place and return its length.",
        case([expected, 0], 2),
    )
    p.memory(
        "sort_groups",
        [GROUPS],
        GROUPS,
        seq(
            mut(
                a,
                lambda groups: fold(
                    call("std.collections.sort_keys", groups),
                    0,
                    lambda _, i: call("std.collections.sort_group", groups, i),
                ),
            ),
            ["move", a],
        ),
        "Sort an owned map by key and sort each group of integers ascending.",
        case([list(reversed(expected))], [{"key": "z", "value": [1, 4]}, expected[1]]),
    )
    return p
