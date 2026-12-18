"""Pure lease decisions. Only the standalone host owns descriptors."""

from .graph import (
    BOOL,
    I64,
    Package,
    a,
    b,
    between,
    both,
    c,
    case,
    choose,
    either,
    eq,
    field,
    result,
)
from .net import ACTION, EMPTY, EVENT, HANDLE, KIND, LISTENER, OP, PEER, action, event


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


def service_resources():
    """Check event-local references. Only the supervisor can validate the actual socket."""
    p = resource_package()
    p.manifest["version"] = "2.1.0"
    handle, listener, peer = field(b, "handle"), field(a, "listener"), field(a, "peer")
    empty = ["literal", HANDLE, EMPTY]
    unused = eq(handle, empty)
    idle = eq(peer, empty)
    same_listener = both(["not", unused], eq(handle, listener), idle)

    def on(*labels):
        return either(*(eq(field(a, "kind"), ["literal", KIND, label]) for label in labels))

    def is_action(label):
        return eq(field(b, "kind"), ["literal", OP, label])

    same_peer = both(["not", unused], eq(handle, peer), on("accepted", "received", "eof", "sent"))
    accepting = on("listening", "closed", "timeout", "disconnected")
    valid = either(
        both(is_action("stop"), unused),
        both(is_action("bind"), unused, eq(listener, empty), idle, on("start", "closed")),
        both(is_action("listen"), same_listener, on("bound")),
        both(is_action("accept"), same_listener, accepting),
        both(is_action("receive"), same_peer, ["not", on("eof")]),
        both(is_action("send"), same_peer),
        both(
            is_action("close"),
            either(same_peer, both(same_listener, either(on("bound"), accepting))),
        ),
    )
    current = event("received", LISTENER, PEER, 2)
    end = event("eof", LISTENER, PEER)
    p.add(
        "current_action",
        [EVENT, ACTION],
        BOOL,
        valid,
        "Check that a TCP action uses the listener or peer supplied by this service event "
        "and respects peer retirement, EOF and shutdown.",
        case([event("start"), action("bind")], True),
        case([event("bound", LISTENER), action("listen", LISTENER, 64)], True),
        case([event("listening", LISTENER), action("accept", LISTENER, 0, 500)], True),
        case([current, action("receive", PEER, 4, 500)], True),
        case([current, action("send", PEER, 0, 500)], True),
        case([current, action("close", LISTENER)], False),
        case([current, action("accept", LISTENER, 0, 500)], False),
        case([current, action("send", dict(PEER, generation=1), 0, 500)], False),
        case([current, action("send", dict(PEER, nonce=445), 0, 500)], False),
        case([event("received", LISTENER), action("send", EMPTY, 0, 500)], False),
        case([end, action("receive", PEER, 4, 500)], False),
        case([end, action("close", PEER)], True),
        case([event("closed", LISTENER), action("close", LISTENER)], True),
        case([event("closed", LISTENER), action("send", PEER, 0, 500)], False),
        case([event("timeout", LISTENER), action("accept", LISTENER, 0, 500)], True),
        case([event("disconnected", LISTENER, PEER), action("send", PEER, 0, 500)], False),
        case([event("shutdown", LISTENER), action("close", LISTENER)], False),
        case([event("shutdown"), action("stop")], True),
        requires=True,
        ensures=eq(result, valid),
        semantic={
            "terms": ["listener", "peer", "service", "handle", "lifetime", "TCP"],
            "limitations": [
                (
                    "An event is input data. The supervisor must validate the live slot, grants, "
                    "output, timeouts and concurrent tasks."
                )
            ],
        },
    )
    return p
