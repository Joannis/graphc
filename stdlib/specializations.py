"""Finite monomorphizations with shared semantic identities and executable contracts."""

from itertools import pairwise, permutations

from .graph import (
    I64,
    MIN,
    a,
    add,
    at,
    b,
    both,
    case,
    choose,
    either,
    eq,
    field,
    length,
    let,
    prop,
    result,
)

ORDER = {
    "key": "collection.sort",
    "description": "Produce an ordered permutation of a collection.",
    "terms": ["ascending", "order", "unordered", "ordered", "permutation", "sorting"],
}


def sorting(p):
    for scalar in ("i32", "i64", "tagged"):
        tagged = scalar == "tagged"
        elem = {"record": {"key": "i32", "tag": "i32"}} if tagged else scalar
        array = {"array": elem, "length": 3}

        def key(x, tagged=tagged):
            return field(x, "key") if tagged else x

        def compare(xs, i, j):
            left, right = at(xs, i), at(xs, j)
            swapped = ["put", ["put", xs, i, right], j, left]
            return choose(["gt", key(left), key(right)], swapped, xs)

        def network(xs, pairs):
            if not pairs:
                return xs
            return let(compare(xs, *pairs[0]), lambda step: network(step, pairs[1:]))

        def permutation(order, stable):
            same = eq(result, ["array", *(at(a, i) for i in order)])
            # Inversions must be strictly ordered. Equal keys can never
            # reverse their source order in a stable result.
            if stable:
                for i, j in pairwise(order):
                    if i > j:
                        same = both(same, ["lt", key(at(a, i)), key(at(a, j))])
            return same

        xs = (
            [{"key": 2, "tag": 1}, {"key": 2, "tag": 2}, {"key": 1, "tag": 3}]
            if tagged
            else [2, 2, 1]
        )
        for stable in (True, False):
            pairs = [(0, 1), (1, 2), (0, 1)] if stable else [(0, 2), (0, 1), (1, 2)]
            positions = [2, 0, 1] if stable else [2, 1, 0]
            sorted_result = both(
                *[["le", key(at(result, i)), key(at(result, i + 1))] for i in range(2)]
            )
            permuted = either(*(permutation(order, stable) for order in permutations(range(3))))
            law = both(sorted_result, permuted, eq(length(a), length(result)))
            strategy = "insertion" if stable else "exchange"
            properties = ["sorted", "permutation", "length_preserved"] + (
                ["stable"] if stable else []
            )
            p.add(
                f"sort3_{scalar}_{strategy}",
                [array],
                array,
                network(a, pairs),
                "Order three values using a fixed compare-and-exchange network.",
                case([xs], [xs[i] for i in positions]),
                prop(law, cases=16),
                ensures=law,
                semantic=ORDER
                | {
                    "strategy": strategy,
                    "variant": "stable" if stable else "default",
                    "properties": properties,
                    "constraints": {"order": "ascending", "in_place": False},
                    "estimates": {
                        "worst_case_time": "3 comparisons",
                        "auxiliary_space": "fixed array",
                    },
                },
            )


def numeric(p):
    array = {"array": "i32", "length": 4}
    x, y, z, w = (at(a, i) for i in range(4))
    total = add(add(add(x, y), z), w)
    implementations = {
        "generic_cpu": total,
        "arm64": add(add(x, y), add(z, w)),
        "x86_64": add(add(x, z), add(y, w)),
    }
    for target, body in implementations.items():
        p.add(
            "sum4_" + target,
            [array],
            "i32",
            body,
            "Sum four signed 32-bit lanes with modular arithmetic.",
            case([[2147483647, 0, 1, 0]], -2147483648),
            prop(eq(result, total)),
            ensures=eq(result, total),
            semantic={
                "key": "numeric.sum",
                "strategy": target,
                "targets": [target],
                "numeric": "i32_modular",
                "terms": ["sum", "addition", "reduction", "lanes"],
                "properties": ["modular_sum"],
                "estimates": {"worst_case_time": "3 additions"},
            },
        )
    valid = both(["ne", b, 0], either(["ne", a, MIN], ["ne", b, -1]))
    p.add(
        "divide",
        [I64, I64],
        I64,
        ["div", a, b],
        "Truncate signed integer division toward zero on its defined domain.",
        case([-7, 3], -2),
        requires=valid,
        ensures=eq(result, ["div", a, b]),
        semantic={
            "terms": ["quotient", "division"],
            "limitations": ["Nonzero divisor and representable quotient required."],
            "challenges": [{"requires": True, "ensures": True}],
        },
    )
