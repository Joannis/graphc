"""Loopback-only GraphC Studio. Each process owns one MCP session."""
import argparse
import json
import secrets
import subprocess
import threading
import sys
from presentation import Presenter
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


class Studio:
    def __init__(self, binary, db, options=(), agent=None):
        self.agent = agent
        self.demo_nodes = {}
        self.tx = self.review = self.staged = None
        self.seq = 0
        self.proc = subprocess.Popen(
            [binary, "--db", db, "--structured-only", *options],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                "clientInfo": {"name": "studio", "version": "1"}})
        self.rpc("notifications/initialized", {}, notify=True)
        self.tools = {tool["name"] for tool in self.rpc("tools/list", {})["tools"]}
        self.budgets = "graph.budget" in self.tools

    def close(self):
        self.proc.stdin.close()
        self.proc.wait()
        self.proc.stdout.close()

    def rpc(self, method, params, notify=False):
        self.seq += 1
        msg = dict(jsonrpc="2.0", method=method, params=params)
        if not notify:
            msg["id"] = self.seq
        self.proc.stdin.write(json.dumps(msg, allow_nan=False) + "\n")
        self.proc.stdin.flush()
        if notify:
            return
        reply = json.loads(self.proc.stdout.readline())
        if reply.get("id") != self.seq or "error" in reply:
            raise ValueError(reply.get("error", "Unexpected MCP response"))
        return reply["result"]

    def call(self, operation, **args):
        reply = self.rpc("tools/call", {"name": "graph." + operation, "arguments": args})
        data = reply.get("structuredContent")
        if data is None or (reply["isError"] and operation not in {"verify", "commit"}):
            raise ValueError(json.dumps(data or reply["content"]))
        return data

    def demo(self):
        tx = self.call("begin")["tx"]
        arg = ["arg", 0]

        def function(name, body):
            payload = {"interface": {"params": ["i64"], "result": "i64"},
                       "effects": [], "body": body}
            return self.call("create", tx=tx, kind="function", name=name,
                             payload=payload)["id"]

        count = function("Failure count", ["if", ["lt", arg, 1], 1, arg])
        schedule = function("Backoff", ["if", ["eq", arg, 1], 5000,
                                        ["if", ["eq", arg, 2], 15000, 60000]])
        assumptions = []
        for name, subject, expected in [
                ("Clamp count", count, ["if", ["lt", arg, 1], 1, arg]),
                ("Delay schedule", schedule, ["if", ["eq", arg, 1], 5000,
                                              ["if", ["eq", arg, 2], 15000, 60000]])]:
            spec = {"requires": True, "ensures": ["eq", ["result"], expected],
                    "assumptions": []}
            assumptions.append(self.call("create", tx=tx, kind="contract", name=name,
                      payload={"subject": subject, "contract": spec})["id"])
        delay = function("Retry delay", ["if", ["ge", arg, 4], -1,
                                         ["call", schedule, ["call", count, arg]]])
        for name, condition, result in [
                ("First failure", ["le", arg, 1], 5000),
                ("Second failure", ["eq", arg, 2], 15000),
                ("Third failure", ["eq", arg, 3], 60000),
                ("Stop retrying", ["ge", arg, 4], -1)]:
            spec = {"requires": condition, "ensures": ["eq", ["result"], result],
                    "assumptions": assumptions}
            self.call("create", tx=tx, kind="contract", name=name,
                      payload={"subject": delay, "contract": spec})
        self.call("add_test", tx=tx, name="Retry limit", subject=delay,
                  args=[4], expected=-1)
        self.demo_head = self.call("commit", tx=tx)["committed"]
        self.demo_nodes = {delay: "retry", count: "count", schedule: "delay"}

    def dispatch(self, op, p):
        if op == "load":
            head = self.call("history")
            view = {"tx": self.tx} if self.tx else {"snapshot": head["head"]}
            found = self.call("search", **view, text=p.get("text", ""),
                              offset=p.get("offset", 0), limit=64)
            for item in found["items"]:
                key = item["id"]
                item.update(self.call("query", id=key, fields=["dependencies", "obligations"], **view))
                ev = self.call("evidence", id=key, **view)
                item["statuses"] = [e["status"] for e in ev["items"]]
                item["evidenceTotal"] = max(ev["total"], len(item.pop("obligations", [])))
            demo = self.demo_nodes if self.demo_nodes and not self.tx and head["head"] == self.demo_head else {}
            return dict(demo=demo, graph=found, history=head, review=self.review, staged=self.staged,
                        agent=bool(self.agent), policy=self.call("requirements"),
                        version=self.version(head["head"]))
        version = p["version"]
        if version != self.version(self.call("history")["head"]):
            raise ValueError("View changed. Refresh Studio before continuing.")
        view = {"tx": self.tx} if self.tx else {"snapshot": version[0]}
        key = p.get("id")
        if op == "inspect":
            node = self.call("query", id=key, fields=["payload", "obligations", "metadata"], **view)
            node["evidence"] = self.call("evidence", id=key, verbose=True, **view)
            node["impact"] = self.call("impact", id=key, **view)
            if node["kind"] == "function":
                node["expressions"] = self.call("expressions", id=key, **view)
                if self.budgets:
                    node["budgets"] = self.call("budget", id=key, observe=False, **view)
                if "graph.work" in self.tools and not self.tx:
                    work = self.rpc("tools/call", {"name": "graph.work",
                                                   "arguments": dict(view, ids=[key])})
                    if not work["isError"]:
                        node["owner"] = work["structuredContent"]["items"][0].get("owner")
            if node["kind"] == "function" and "body" in node["payload"]:
                node["edit"] = json.dumps({"changes": [{"op": "graph.mutate", "args": {
                    "id": key, "if_revision": node["revision"], "body": node["payload"]["body"]}}]},
                    indent=2)
            return node
        if op == "agent" and self.agent:
            request = dict(prompt=p["prompt"], node=self.call("query", id=key, **view))
            result = subprocess.run([self.agent], input=json.dumps(request), text=True,
                                    stdout=subprocess.PIPE, timeout=120, check=True)
            return {"proposal": result.stdout}
        if op == "diff":
            return self.call("diff", **view, **{"from": p["from"]})
        if op == "counterexamples":
            cases = self.call(op, id=key, **view)
            for row in cases["items"]:
                args = row.get("details", {}).get("args")
                if isinstance(args, list):
                    row["replayArgs"] = json.dumps(args)
            return cases
        if op in ("information_flow", "explain"):
            return self.call(op, id=key, **view)
        if op in ("execute", "profile"):
            args = json.loads(p["args"])
            inputs = {"args": args} if op == "execute" else {"inputs": [args]}
            if op == "execute" and "input" in p:
                inputs["input"] = p["input"]
            return self.call(op, id=key, **inputs, **view)
        if op == "compare":
            arguments = json.loads(p["args"])
            if not isinstance(arguments, list):
                raise ValueError("Enter one JSON array of function arguments")
            observed = self.call("profile", id=key, inputs=[arguments], **view,
                                 request={"candidates": [p["candidate"]], "specialize": False,
                                          "repetitions": 128})
            return {"measurements": observed["profile"]["measurements"],
                    "excluded": observed.get("excluded", [])}
        if op == "measure_budgets" and self.budgets:
            return self.call("budget", id=key, observe=True, **view)
        if op == "verify":
            return self.call("verify", verbose=True, **view)
        if op == "preview" and not self.tx:
            proposal = json.loads(p["proposal"])
            if not isinstance(proposal, dict) or set(proposal) - {"changes", "refs"}:
                raise ValueError("Expected a batch with changes and optional refs")
            review = self.call("preview", **proposal, if_base=version[0])
            review["proposal"] = p["proposal"]
            self.review = review
            return review
        if op == "stage" and self.review and not self.tx:
            tx = self.call("begin")["tx"]
            try:
                result = self.call("stage_review", review=self.review["review"], tx=tx)
            except Exception:
                self.call("abort", tx=tx)
                raise
            self.tx = tx
            self.staged = self.review
            self.review = None
            return result
        if op == "discard":
            if self.tx:
                self.call("abort", tx=self.tx)
            self.tx = self.staged = self.review = None
            return {"discarded": True}
        if op == "commit" and self.tx:
            result = self.call("commit", tx=self.tx)
            if result.get("ok"):
                self.tx = self.staged = None
            return result
        raise ValueError("Action unavailable in this view")

    def version(self, head):
        return [head, (self.review or self.staged or {}).get("review"), bool(self.tx)]


def browser_value(value):
    """Keep 64-bit literals exact even in browsers with double-only JSON numbers."""
    if isinstance(value, int) and abs(value) >= 2**53:
        return str(value)
    if isinstance(value, list):
        return [browser_value(item) for item in value]
    if isinstance(value, dict):
        return {key: browser_value(item) for key, item in value.items()}
    return value


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def respond(self, data, mime, status=200):
        self.send_response(status)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; style-src 'self' 'unsafe-inline'; "
                         "frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        files = {"/": ("index.html", "text/html"), "/studio.js": ("studio.js", "text/javascript"),
                 "/studio.css": ("studio.css", "text/css")}
        if hasattr(self.server, "promises"):
            files = {"/": ("promises.html", "text/html"),
                     "/promises.js": ("promises.js", "text/javascript"),
                     "/promises.css": ("promises.css", "text/css")}
        if self.path not in files or self.headers.get("Host") != self.server.host:
            return self.send_error(404)
        name, mime = files[self.path]
        self.respond(Path(__file__).with_name(name).read_bytes(), mime)

    def do_POST(self):
        if (self.path != "/rpc" or self.headers.get("Host") != self.server.host
                or self.headers.get("Origin") != "http://" + self.server.host
                or self.headers.get("X-Studio") != self.server.token):
            return self.send_error(403)
        try:
            size = int(self.headers["Content-Length"])
            if not 0 < size <= 2**20:
                raise ValueError("Expected a request of at most 1 MiB")
            p = json.loads(self.rfile.read(size))
            if hasattr(self.server, "promises"):
                result = self.server.promises.dispatch(p.pop("op"), p)
                return self.respond(json.dumps(result).encode(), "application/json")
            if p.get("op") == "poll":
                revision = None
                validate = hasattr(self.server, "studio")
                if validate and self.server.presenter.needs_revision(p):
                    with self.server.lock:
                        studio = self.server.studio
                        revision = studio.version(studio.call("history")["head"])
                reply = self.server.presenter.poll(p, revision, validate=validate)
                return self.respond(json.dumps(reply).encode(), "application/json")
            with self.server.lock:
                result = self.server.studio.dispatch(p.pop("op"), p)
            self.respond(json.dumps(browser_value(result)).encode(), "application/json")
        except (ValueError, KeyError, TypeError, AttributeError, OSError, AssertionError,
                subprocess.SubprocessError, RecursionError) as error:
            self.respond(json.dumps({"message": str(error)}).encode(), "application/json", 400)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--db", type=Path)
    source.add_argument("--demo", action="store_true")
    source.add_argument("--promise", type=Path, help="Open the plain-language promise editor")
    policy = parser.add_mutually_exclusive_group()
    policy.add_argument("--policy")
    policy.add_argument("--policy-file")
    profile = parser.add_mutually_exclusive_group()
    for flag in ("-O2", "-O3", "-Ohost"):
        profile.add_argument(flag, dest="profile", action="store_const", const=flag)
    parser.add_argument("--solver-ms", type=int)
    parser.add_argument("--solver-rlimit", type=int)
    parser.add_argument("--agent", help="Trusted local JSON proposal executable")
    parser.add_argument("--promise-ai", action="store_true", help="Enable the signed-in Codex assistant")
    parser.add_argument("--fleet-checkout", type=Path, help="Enable requests through this Qwen Fleet checkout")
    parser.add_argument("--mcp", default="graph-mcp")
    parser.add_argument("--stdio", action="store_true", help="Serve presentation MCP on stdin/stdout")
    parser.add_argument("--no-browser", action="store_true")
    args = parser.parse_args()
    if not args.promise and (args.promise_ai or args.fleet_checkout):
        parser.error("--promise-ai and --fleet-checkout require --promise")
    if args.promise:
        from promises import PromiseMCP, Promises, ask_codex
        if args.fleet_checkout and not (args.fleet_checkout / "fleet/client.py").is_file():
            parser.error("--fleet-checkout must name a Qwen Fleet checkout")
        try:
            promises = Promises(args.promise, args.mcp,
                                args.fleet_checkout.resolve() if args.fleet_checkout else None,
                                ask_codex if args.promise_ai else None)
        except (ValueError, OSError) as error:
            parser.error(str(error))
        return serve(args, "promises", promises, PromiseMCP(promises))
    options = []
    if args.policy_file:
        options = ["--policy-file", args.policy_file]
    elif args.policy:
        options = ["--policy", args.policy]
    if args.profile:
        options.append(args.profile)
    for flag, limit in (("--solver-ms", args.solver_ms), ("--solver-rlimit", args.solver_rlimit)):
        if limit is not None:
            options.extend((flag, str(limit)))
    if args.db and not args.db.is_file():
        parser.error("Select an existing database or use --demo")
    studio = Studio(args.mcp, str(args.db) if args.db else ":memory:", options, args.agent)
    try:
        if args.demo:
            studio.demo()
        serve(args, "studio", studio, Presenter())
    finally:
        studio.close()


def serve(args, mode, state, presenter):
    try:
        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            setattr(server, mode, state)
            server.lock = threading.Lock()
            server.host = "127.0.0.1:" + str(server.server_port)
            server.token = secrets.token_urlsafe(32)
            url = "http://" + server.host + "/#" + server.token
            server.presenter = presenter
            if args.stdio:
                threading.Thread(target=server.presenter.serve, args=(server,), daemon=True).start()
            print(url, file=sys.stderr if args.stdio else sys.stdout, flush=True)
            if not args.no_browser:
                webbrowser.open(url)
            server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
