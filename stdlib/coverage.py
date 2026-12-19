"""Stronger release lines. Keep previous recipes and their dependencies intact."""

from .graph import (
    I64, MAX, MIN, NUMBERS, a, at, b, between, both, case, choose,
    each, eq, guard, length, mul, result, sub, view,
)


def theorem(fn, ensures, *, invariant=None, requires=True):
    assert "contract" not in fn
    info = fn["semantic"]
    info["specification_version"] = 2
    fn["contract"] = {"requires": info.pop("requires", requires), "ensures": ensures}
    if invariant is not None:
        fn["contract"]["invariant"] = invariant


acc, count = ["local", 0], ["local", 1]
j = ["proof_index"]


def in_prefix(end):
    return both(["ge", j, 0], ["lt", j, end])


def extrema(p):
    for name, op in (("min", "le"), ("max", "ge")):
        def bound(value, seen):
            return both(
                choose(["le", seen, 1], eq(value, at(a, 0)), True),
                choose(in_prefix(seen), [op, value, at(a, j)], True),
            )

        fn = p.functions[name + "_of"]
        theorem(fn, bound(result, length(a)), invariant=bound(acc, count))
        fn["semantic"]["limitations"] = [
            "The proof establishes the bound and singleton case. Use the index operation "
            "when the proof must also identify a witness in the input."
        ]

        # Carry the position as the accumulator. The type checker sees the
        # element reads and the inductive proof must show their safety.
        def witness(i, seen):
            return both(
                choose(eq(seen, 0), eq(i, 0), between(i, 0, sub(seen, 1))),
                choose(in_prefix(seen), [op, at(a, i), at(a, j)], True),
            )

        p.memory(
            name + "_index", [view(NUMBERS)], I64,
            each(a, 0, lambda i, x, k: choose([op, at(a, i), x], i, k)),
            f"Identify a position attaining the {name}imum of a nonempty integer vector.",
            case([[5, -2, 8, 8, -2]], 1 if name == "min" else 2),
            case([[MAX]], 0),
            requires=["gt", length(a), 0],
            ensures=witness(result, length(a)), invariant=witness(acc, count),
        )


def search(p):
    def first(i, seen):
        return both(
            choose(eq(i, -1), True,
                   both(between(i, 0, sub(seen, 1)), eq(at(a, i), b))),
            choose(in_prefix(choose(eq(i, -1), seen, i)), ["ne", at(a, j), b], True),
        )

    theorem(p.functions["index_of"], first(result, length(a)), invariant=first(acc, count))

    def ordered(ok, seen):
        return both(
            choose(["le", seen, 1], ok, True),
            choose(both(ok, ["gt", j, 0], ["lt", j, seen]),
                   ["le", at(a, sub(j, 1)), at(a, j)], True),
        )

    fn = p.functions["is_sorted"]
    theorem(fn, ordered(result, length(a)), invariant=ordered(acc, count))
    fn["semantic"]["limitations"] = [
        "A positive result implies adjacent order. The converse is proved for length 0 or 1."
    ]


def durations(p):
    for name, unit in (("seconds", 1_000_000_000), ("milliseconds", 1_000_000),
                       ("microseconds", 1_000)):
        # This specialization checks the exact representable input interval
        # before multiplication. Negative division rounds towards zero.
        domain = between(a, -((-MIN) // unit), MAX // unit)
        fn = p.functions[name]
        fn["payload"]["body"] = guard(domain, mul(a, unit))
        fn["semantic"]["version"] = 2
        fn["tests"] += tuple(case([n], n * unit) for n in (-((-MIN) // unit), 0, MAX // unit))
        theorem(fn, eq(result, mul(a, unit)), requires=domain)
