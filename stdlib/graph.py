"""Small authoring helpers. All functions lower to ordinary GraphC expressions."""

from dataclasses import dataclass
from uuid import UUID, uuid5

_NAMESPACE = UUID("e9eeaa0c-a8cb-4de0-88d5-0ebc53363020")
LIMIT = 16 * 1024 * 1024
MIN, MAX = -(2**63), 2**63 - 1
I64, BOOL, TEXT, BYTES = "i64", "bool", "string", "bytes"
NUMBERS = {"vector": I64}
STRINGS = {"vector": TEXT}
GROUPS = {"map": [TEXT, NUMBERS]}
a, b, c, d, e, f = (["arg", i] for i in range(6))
result = ["result"]


def uid(symbol):
    """Public identities are stable across releases, including revised implementations."""
    return str(uuid5(_NAMESPACE, symbol))


def view(t):
    return {"view": t}


def exclusive(t):
    return {"mut": t}


def call(symbol, *args):
    return ["call", uid(symbol), *args]


@dataclass(frozen=True)
class Result:
    """Construct GraphC's ordinary tagged Result. Only the active arm carries a value."""

    success: object
    error: object

    @property
    def type(self):
        return {"ok": self.success, "error": self.error}

    def ok(self, value):
        return ["ok", self.error, value]

    def fail(self, error):
        if isinstance(error, str):
            error = ["literal", self.error, error]
        return ["error", self.success, error]

    def check(self, predicate, value, error):
        return choose(predicate, self.ok(value), self.fail(error))


@dataclass
class _Bind:
    arguments: list
    names: tuple
    body: object
    alternatives: tuple = ()


def _bind(arguments, count, make):
    names = tuple(object() for _ in range(count))
    return _Bind(arguments, names, make(*names))


def _lower(expr, scope=()):
    if isinstance(expr, _Bind):
        args = _lower(expr.arguments, scope)
        return [
            *args,
            _lower(expr.body, expr.names + scope),
            *(_lower(other, scope) for other in expr.alternatives),
        ]
    if isinstance(expr, list):
        return [_lower(part, scope) for part in expr]
    if isinstance(expr, dict):
        return {key: _lower(part, scope) for key, part in expr.items()}
    if type(expr) is object:
        return ["local", scope.index(expr)]
    return expr


def let(value, body):
    return _bind(["let", value], 1, body)


def seq(*actions):
    """Run in order and return the last value."""
    if len(actions) == 1:
        return actions[0]
    return let(actions[0], lambda _: seq(*actions[1:]))


def mut(owner, body):
    return _bind(["mut", owner], 1, body)


def try_alloc(allocation, success, failure):
    owner = object()
    return _Bind(["try_alloc", allocation], (owner,), success(owner), (failure,))


def each(source, initial, step):
    return _bind(["each", source, initial], 3, step)


def fold(count, initial, step, limit=LIMIT):
    return _bind(["fold", limit, count, initial], 2, step)


def build(t, capacity, fill):
    return let(["alloc", t, capacity], lambda owner: seq(mut(owner, fill), ["move", owner]))


def copy(t, source):
    return let(source, lambda src: build(t, length(src), lambda out: ["extend", out, src]))


def length(value):
    return ["length", value]


def at(value, index):
    return ["at", value, index]


def field(value, name):
    return ["field", value, name]


def add(x, y):
    return ["add", x, y]


def sub(x, y):
    return ["sub", x, y]


def mul(x, y):
    return ["mul", x, y]


def eq(x, y):
    return ["eq", x, y]


def both(*conditions):
    if len(conditions) == 1:
        return conditions[0]
    return ["and", conditions[0], both(*conditions[1:])]


def either(*conditions):
    if len(conditions) == 1:
        return conditions[0]
    return ["or", conditions[0], either(*conditions[1:])]


def between(n, lo, hi):
    return both(["ge", n, lo], ["le", n, hi])


def choose(test, yes, no):
    return ["if", test, yes, no]


def guard(test, value=True):
    return ["assert", test, value]


def require_success(value):
    """Checked projection for strict callers whose result cannot hold an owner."""
    return let(value, lambda answer: guard(["is_ok", answer], ["unwrap", answer]))


def append_validated(outcome, destination, count, write):
    """Reserve once after domain validation. Only infallible writes may follow."""
    return let(
        count,
        lambda size: choose(
            ["try_reserve", destination, add(length(destination), size)],
            seq(write, outcome.ok(size)),
            outcome.fail("insufficient_memory"),
        ),
    )


def binary(data):
    return {"hex": (data if isinstance(data, bytes) else data.encode()).hex()}


def case(args, expected, *, input=None, output=None, replay=None):
    test = {"args": args, "expected": expected}
    if input is not None:
        test["input"] = binary(input)
    if output is not None:
        test["expected_output"] = binary(output)
    if replay is not None:
        test["replay"] = replay
    return test


def prop(predicate, seed=9137, cases=48):
    return {"suite": "property", "predicate": _lower(predicate), "seed": seed, "cases": cases}


class Package:
    def __init__(self, name, version="2.0.0", dependencies=()):
        self.name = f"std.{name}"
        self.manifest = {
            "format": "graphc.package/1",
            "name": self.name,
            "module": uid(self.name),
            "version": version,
            "dependencies": {f"std.{dep}": "^2.0.0" for dep in dependencies},
        }
        self.functions = {}

    def add(
        self,
        name,
        params,
        result,
        body,
        doc,
        *tests,
        effects=(),
        capabilities=None,
        inline=False,
        public=True,
        ensures=None,
        requires=True,
        assumptions=(),
        invariant=None,
        semantic=None,
    ):
        if not tests or name in self.functions:
            raise ValueError(f"duplicate or untested function {self.name}.{name}")
        payload = {
            "interface": {"params": params, "result": result},
            "effects": list(effects),
            "body": _lower(body),
        }
        if capabilities:
            payload["capabilities"] = capabilities
        if inline:
            payload["inline"] = True
        fn = {
            "id": uid(f"{self.name}.{name}"),
            "name": name,
            "description": doc,
            "public": public,
            "payload": payload,
            "tests": tests,
        }
        if ensures is not None:
            fn["contract"] = {"requires": _lower(requires), "ensures": _lower(ensures)}
            if assumptions:
                fn["contract"]["assumptions"] = [uid(symbol) for symbol in assumptions]
            if invariant is not None:
                fn["contract"]["invariant"] = _lower(invariant)
        elif assumptions or invariant is not None:
            raise ValueError(f"{self.name}.{name} has assumptions without a law")
        if public:
            category = self.name.removeprefix("std.")
            if category == "collections":
                category = "collection"
            info = {"key": f"{category}.{name}", "description": doc}
            if ensures is None and requires is not True:
                # This restriction discharges no proof of totality or behavior.
                info["requires"] = _lower(requires)
            if capabilities:
                kinds = {
                    "io.read_at": "filesystem.read",
                    "io.write_at": "filesystem.write",
                    "time.unix_ns": "clock.read",
                }
                info["external"] = {
                    "abi": "graphc.provider/1",
                    "version": "1",
                    "ownership": "value",
                    "permissions": capabilities,
                    "effects": [kinds[n.removesuffix("_checked")] for n in capabilities],
                    "assumptions": [
                        "The launcher-selected provider honors its interface and semantics."
                    ],
                }
            fn["semantic"] = info | (semantic or {})
        self.functions[name] = fn

    def memory(self, *args, effects=(), **kwargs):
        self.add(*args, effects=sorted(["memory", *effects]), **kwargs)

    def reimplement(self, name, body):
        fn = self.functions[name]
        fn["payload"]["body"] = _lower(body)
        if fn["public"]:
            fn["semantic"]["version"] = 3

    def replace(self, name, result, body, doc, *tests, params=None, semantic=None, **contract):
        """Revise an export on a new major line and require fresh tests and explicit laws."""
        old = self.functions.pop(name)
        payload = old["payload"]
        details = old["semantic"]
        retained = {k: details[k] for k in ("key", "terms", "numeric") if k in details}
        self.add(
            name,
            params if params is not None else payload["interface"]["params"],
            result,
            body,
            doc,
            *tests,
            effects=payload["effects"],
            semantic=retained
            | {"version": 3, "specification_version": 3, "capability_version": 3}
            | (semantic or {}),
            **contract,
        )

    def source(self):
        return {"manifest": self.manifest, "functions": list(self.functions.values())}
