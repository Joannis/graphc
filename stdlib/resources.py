"""Pure lease decisions. Only the standalone host owns descriptors."""

from .graph import BOOL, I64, Package, a, b, between, both, c, case, choose, eq, result


def resource_package():
    p = Package("resource")
    room = both(between(b, 1, 64), ["ge", a, 0], ["lt", a, b])
    p.add(
        "can_acquire",
        [I64, I64],
        BOOL,
        room,
        "Check whether a nonnegative live ticket count fits another owner under a 1..64 limit.",
        case([0, 1], True),
        case([63, 64], True),
        case([64, 64], False),
        case([0, 65], False),
        case([-1, 1], False),
        ensures=eq(result, room),
        semantic={"terms": ["resource", "capacity", "lease", "pool", "admission"]},
    )
    clean = both(a, b, ["not", c])
    p.add(
        "reusable",
        [BOOL, BOOL, BOOL],
        BOOL,
        clean,
        "Return a connection only if healthy and reset with no transaction pending.",
        *(
            case([ok, reset, busy], ok and reset and not busy)
            for ok in (False, True)
            for reset in (False, True)
            for busy in (False, True)
        ),
        ensures=eq(result, clean),
        semantic={
            "terms": ["connection", "pool", "lease", "release", "discard", "transaction"],
            "limitations": ["The caller supplies observed health, reset and transaction status."],
        },
    )
    for name, op, maximum in (("after_retain", "add", 63), ("after_release", "sub", 64)):
        count = choose(between(a, 1, maximum), [op, a, 1], -1)
        p.add(
            name,
            [I64],
            I64,
            count,
            f"Compute the shared ticket count {name.replace('_', ' ')} or -1 for an invalid transition.",
            case([0], -1),
            case([1], 2 if op == "add" else 0),
            case([63], 64 if op == "add" else 62),
            case([64], -1 if op == "add" else 63),
            case([65], -1),
            ensures=eq(result, count),
            semantic={"terms": ["resource", "shared", "reference", "count", name.split("_")[1]]},
        )
    return p
