"""Fixture-only bounded i64 editor. The host owns the transaction and commit."""
import json
import secrets

GRAMMAR = """Send a JSON array of 1..8 commands. ["q",name] inspects a listed
function, returning [handle,interface,body]. Use current handles h, k.
["m",h,expr] replaces a body. expr = i64 | "x" | ["add"|"sub",expr,expr]
| ["call",k,expr], depth <= 8. ["t",h,input,expected] adds an i64 test.
Group consecutive m/t for reviewed staging. ["r",h,i64] rewrites x+n as
x-(-n) for the supplied n with required equivalence. Staging expires all
handles. ["p",h] proves equivalence to base. ["v"] verifies the draft.
["e",index] reads session evidence. Errors stop the batch, prior groups stand."""


def encode(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False)


class Invalid(ValueError):
    pass


def require(condition, message="malformed"):
    if not condition:
        raise Invalid(message)


def integer(x):
    require(type(x) is int and -(2**63) <= x < 2**63)
    return x


def compact_body(body):
    """Use the edit spelling of the unary parameter in inspection results."""
    if body == ["arg", 0]:
        return "x"
    if isinstance(body, list):
        return [compact_body(item) for item in body]
    return body


class Channel:
    def __init__(self, call, names):
        self.call = call
        self.names = names
        self.tx = call("begin")["tx"]
        self.handles = {}
        self.prefix = secrets.token_hex(4)
        self.evidence = []
        self.ready = False

    def close(self):
        self.handles.clear()
        self.ready = False
        self.tx = None

    def lookup(self, h):
        require(type(h) is str and h in self.handles, "stale")
        return self.handles[h]

    def expression(self, x, depth=0):
        require(depth <= 8)
        if x == "x":
            return ["arg", 0]
        if type(x) is not list:
            return integer(x)
        require(len(x) == 3)
        op, a, b = x
        if op == "call":
            a = self.lookup(a)[0]
        else:
            require(op in ("add", "sub"))
            a = self.expression(a, depth + 1)
        return [op, a, self.expression(b, depth + 1)]

    def edit(self, cmd):
        node, revision = self.lookup(cmd[1])
        if cmd[0] == "m":
            return dict(op="graph.mutate", args=dict(id=node, if_revision=revision,
                                                      body=self.expression(cmd[2])))
        return dict(op="graph.add_test", args=dict(subject=node, args=[integer(cmd[2])],
                                                   expected=integer(cmd[3])))

    def record(self, data):
        self.evidence.append(data)
        return len(self.evidence) - 1

    def checked(self, op, **args):
        data = self.call(op, tx=self.tx, **args)
        if "error" in data or data.get("ok") is False:
            self.ready = False
            raise Invalid(data.get("status", data.get("error", "rejected")), self.record(data))
        return data

    def stage(self, preview):
        self.ready = False
        staged = self.checked("stage_review", review=preview["review"])
        require(staged["staged"], "unstaged")
        self.handles.clear()
        return ["staged", self.record([preview, staged])]

    def step(self, op, *args):
        if op == "e":
            index = integer(args[0])
            require(0 <= index < len(self.evidence), "unknown evidence")
            return self.evidence[index]
        if op == "q":
            name = args[0]
            require(type(name) is str and name in self.names, "unknown function")
            node = self.names[name]
            data = self.checked("query", id=node, fields=["interface", "body"])
            handle = self.prefix + "." + str(self.record(data))
            self.handles[handle] = (node, data["revision"])
            return [handle, data["interface"], compact_body(data["body"])]
        if op == "v":
            data = self.checked("verify")
            require(data.get("ok") is True, "unverified")
            self.ready = True
            return ["verified", data["obligations"], self.record(data)]
        node = self.lookup(args[0])[0]
        if op == "r":
            n = integer(args[1])
            step = dict(action="replace", id=node, pattern=["add", {"bind": "x"}, n],
                        replacement=["sub", {"use": "x"}, integer(-n)], expect=1)
            preview = self.checked("refactor", steps=[step], equivalence=True, summary_only=True)
            require(preview["equivalence"]["status"] == "proven", "unproved")
            return self.stage(preview)
        data = self.checked("equivalence", id=node)
        require(data.get("status") == "proven", "unproved")
        return ["proven", self.record(data)]

    def send(self, line):
        out = []
        try:
            require(self.tx is not None, "closed")
            try:
                require(type(line) is str and len(line.encode()) <= 8192)
                batch = json.loads(line)
            except (ValueError, RecursionError):
                raise Invalid("malformed")
            require(type(batch) is list and 1 <= len(batch) <= 8)
            widths = dict(q=2, m=3, t=4, r=3, p=2, v=1, e=2)
            for cmd in batch:
                require(type(cmd) is list and cmd and type(cmd[0]) is str
                        and widths.get(cmd[0]) == len(cmd))
            while batch:
                if batch[0][0] in ("m", "t"):
                    edits = []
                    while batch and batch[0][0] in ("m", "t"):
                        edits.append(self.edit(batch.pop(0)))
                    out.append(self.stage(self.checked("preview", changes=edits)))
                else:
                    out.append(self.step(*batch.pop(0)))
        except Invalid as exc:
            self.ready = False
            out.append(["error", *exc.args])
        return out
