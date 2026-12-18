"""Parametric declarations attached to public, independently checked representatives."""

from .graph import I64, a, at, b, both, c, case, choose, eq, length, result, view


def generalize(p):
    def family(name, params, output, example, *, maximum=None):
        ordered = maximum is None
        parameters = {"T": {"requires": "total_order" if ordered else "copy"}}
        if maximum is not None:
            parameters["N"] = {"min": 1, "max": maximum}
        p.functions[name]["generic"] = {
            "version": 1,
            "parameters": parameters,
            "interface": {"params": params, "result": output},
            "example": example,
        }

    if p.name == "std.math":
        family("min", ["$T", "$T"], "$T", case([7, 2], 2))
        family("max", ["$T", "$T"], "$T", case([7, 2], 7))
        family("clamp", ["$T"] * 3, "$T", case([9, 1, 4], 4))
        return
    triple = {"array": "$T", "length": 3}
    for strategy in ("insertion", "exchange"):
        family(f"sort3_i64_{strategy}", [triple], triple, case([[2, 1, 2]], [1, 2, 2]))
    family("first_below", [view({"vector": "$T"}), "$T"], I64, case([[7, 2, 4], 3], 1))
    # A variable length representative covers every array within the bound.
    # Its fallback and element are returned unchanged, including entire records.
    capacity = 60
    valid = both(["ge", b, 0], ["lt", b, length(a)])
    body = choose(valid, at(a, b), c)
    p.add(
        "get_or",
        [{"vector": I64, "capacity": capacity}, I64, I64],
        I64,
        body,
        "Return the element at a valid index or the supplied fallback.",
        case([[17, 91], 1, 7], 91),
        case([[], 0, 3], 3),
        case([[1], -1, 2], 2),
        ensures=eq(result, body),
    )
    family(
        "get_or",
        [{"array": "$T", "length": "$N"}, I64, "$T"],
        "$T",
        case([0, 0, 0], 0),
        maximum=capacity,
    )
