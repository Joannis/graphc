"""Pure, typed requests for the graphc.service/1 TCP supervisor."""

from .graph import (
    I64,
    LIMIT,
    Package,
    a,
    b,
    between,
    both,
    c,
    call,
    case,
    choose,
    either,
    eq,
    field,
    guard,
    result,
)

HANDLE = {"record": {"generation": "u64", "nonce": "u64"}}
OP = {"enum": ["bind", "listen", "accept", "receive", "send", "close", "stop"]}
ACTION = {"record": {"handle": HANDLE, "kind": OP, "limit": I64, "timeout_ms": I64}}
KIND = {
    "enum": [
        "start",
        "bound",
        "listening",
        "accepted",
        "received",
        "eof",
        "sent",
        "closed",
        "timeout",
        "disconnected",
        "shutdown",
    ]
}
EVENT = {"record": {"kind": KIND, "listener": HANDLE, "peer": HANDLE, "port": I64, "size": I64}}
EMPTY = {"generation": 0, "nonce": 0}
LISTENER = {"generation": 1, "nonce": 321}
PEER = {"generation": 2, "nonce": 444}


def action(kind, handle=EMPTY, limit=0, timeout=0):
    return {"handle": handle, "kind": kind, "limit": limit, "timeout_ms": timeout}


def event(kind, listener=EMPTY, peer=EMPTY, size=0):
    return {
        "kind": kind,
        "listener": listener,
        "peer": peer,
        "port": 0 if listener == EMPTY else 8080,
        "size": size,
    }


def request(package, op, params, args, expected, description, *, limit=0, timeout=0, requires=True):
    handle = a if HANDLE in params else ["literal", HANDLE, EMPTY]
    fields = action(["literal", OP, op], handle, limit, timeout)
    package.add(
        op,
        params,
        ACTION,
        guard(requires, ["record", fields]) if requires is not True else ["record", fields],
        description,
        case(args, expected),
        requires=requires,
        ensures=both(*(eq(field(result, name), value) for name, value in fields.items())),
        semantic={
            "terms": ["TCP", "socket", "server", "network", "service", op],
            "limitations": [
                (
                    "Constructs a request. Only the standalone service supervisor can perform "
                    "I/O after checking the launcher's listener grant and current handles."
                )
            ],
        },
    )


def advance(package):
    """Reusable single-connection lifecycle. A handler can override any transition."""
    kind = field(a, "kind")
    listener = field(a, "listener")
    peer = field(a, "peer")

    def on(*labels):
        return either(*(eq(kind, ["literal", KIND, label]) for label in labels))

    def net(name, *args):
        return call("std.net." + name, *args)

    accept = choose(
        eq(listener, ["literal", HANDLE, EMPTY]), net("stop"), net("accept", listener, 30000)
    )
    step = net("stop")
    for predicate, operation in [
        (on("sent", "eof"), net("close", peer)),
        (on("accepted", "received"), net("receive", peer, 16384, 5000)),
        (on("listening", "closed", "timeout", "disconnected"), accept),
        (on("bound"), net("listen", listener, 64)),
        (on("start"), net("bind")),
    ]:
        step = choose(predicate, operation, step)

    package.add(
        "advance",
        [EVENT],
        ACTION,
        step,
        "Drive a serial TCP service. Override received to send a reply. "
        "Accept after close, timeout or disconnect and stop on shutdown.",
        case([event("start")], action("bind")),
        case([event("bound", LISTENER)], action("listen", LISTENER, 64)),
        case([event("listening", LISTENER)], action("accept", LISTENER, 0, 30000)),
        case([event("accepted", LISTENER, PEER)], action("receive", PEER, 16384, 5000)),
        case([event("received", LISTENER, PEER, 2)], action("receive", PEER, 16384, 5000)),
        case([event("sent", LISTENER, PEER, 8)], action("close", PEER)),
        case([event("eof", LISTENER, PEER)], action("close", PEER)),
        case([event("closed", LISTENER)], action("accept", LISTENER, 0, 30000)),
        case([event("timeout", LISTENER)], action("accept", LISTENER, 0, 30000)),
        case([event("disconnected", LISTENER)], action("accept", LISTENER, 0, 30000)),
        case([event("closed")], action("stop")),
        case([event("shutdown")], action("stop")),
    )


def net_package():
    p = Package("net")
    request(p, "bind", [], [], action("bind"), "Request a TCP socket bound to the granted address.")
    request(
        p,
        "listen",
        [HANDLE, I64],
        [LISTENER, 64],
        action("listen", LISTENER, 64),
        "Start listening with a backlog of 1 to 1024.",
        limit=b,
        requires=between(b, 1, 1024),
    )
    request(
        p,
        "accept",
        [HANDLE, I64],
        [LISTENER, 5000],
        action("accept", LISTENER, 0, 5000),
        "Accept one TCP peer before the timeout in milliseconds.",
        timeout=b,
        requires=between(b, 1, 60000),
    )
    request(
        p,
        "receive",
        [HANDLE, I64, I64],
        [PEER, 32, 5000],
        action("receive", PEER, 32, 5000),
        "Append up to the given number of TCP bytes to the input snapshot. "
        "A short read is progress. The last argument is a timeout in milliseconds.",
        limit=b,
        timeout=c,
        requires=both(between(b, 1, LIMIT), between(c, 1, 60000)),
    )
    request(
        p,
        "send",
        [HANDLE, I64],
        [PEER, 1000],
        action("send", PEER, 0, 1000),
        "Send the entire staged output before the timeout in milliseconds.",
        timeout=b,
        requires=between(b, 1, 60000),
    )
    request(
        p,
        "close",
        [HANDLE],
        [PEER],
        action("close", PEER),
        "Close the current peer or an idle TCP listener and retire its handle.",
    )
    request(p, "stop", [], [], action("stop"), "Stop the service and release its sockets.")
    advance(p)
    return p
