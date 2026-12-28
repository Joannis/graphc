"""Small stdio MCP endpoint. Presentation commands never invoke graph mutations."""
import json
import queue
import sys
import threading
import time

VIEWS = ("Architecture", "Dependencies", "Expressions", "Evidence", "Changes")
TOOLS = {
    "studio.state": "Read the visible node IDs, selected node, view and revision. "
                    "Call this before presenting. Only currently loaded nodes can be shown.",
    "studio.show": "Focus a visible UUID, choose a view, highlight related UUIDs and "
                   "display a plain text note. Waits for the browser to apply the view."
}


def schema(name):
    fields = {"view_id": {"type": "string", "maxLength": 64}}
    if name == "studio.show":
        fields.update({
            "version": {"type": "array", "minItems": 3, "maxItems": 3},
            "id": {"type": "string"},
            "view": {"type": "string", "enum": list(VIEWS)},
            "highlight": {"type": "array", "items": {"type": "string"}, "maxItems": 64},
            "note": {"type": "string", "maxLength": 1200},
        })
    return {"name": name, "description": TOOLS[name],
            "inputSchema": {"type": "object", "properties": fields,
                            "additionalProperties": False}}


class Presenter:
    def __init__(self):
        self.lock = threading.Lock()
        self.views = {}
        self.pending = {}
        self.observed = {}
        self.sequence = 0

    def needs_revision(self, request):
        with self.lock:
            return request["state"].get("view_id", "") in self.pending

    def poll(self, request, authoritative=None, validate=False):
        with self.lock:
            state = request["state"]
            key = state.get("view_id", "")
            if not isinstance(key, str) or len(key) > 64:
                raise ValueError("Invalid browser view identity")
            now = time.monotonic()
            for view, (_, updated) in list(self.views.items()):
                if now - updated > 10:
                    self.views.pop(view)
                    self.observed.pop(view, None)
            if key not in self.views and len(self.views) >= 16:
                raise ValueError("Too many connected Studio views")
            self.views[key] = (state, now)
            if key not in self.pending:
                return {}
            command, receipt = self.pending[key]
            if validate and authoritative is None:
                return {}
            if validate and authoritative != command["version"]:
                receipt.put(("Graph changed. Refresh Studio and read studio.state again.", state))
                del self.pending[key]
                return {}
            if request.get("ack") == command["seq"]:
                error = request.get("error")
                if state["version"] != command["version"]:
                    error = "Graph changed. Read studio.state again."
                receipt.put((error, state))
                del self.pending[key]
                return {}
            return command

    def present(self, name, args):
        if name not in TOOLS or set(args) - set(schema(name)["inputSchema"]["properties"]):
            raise ValueError("Unknown presentation command or fields")
        with self.lock:
            now = time.monotonic()
            active = [key for key, (_, updated) in self.views.items() if now - updated <= 10]
            if not active:
                raise ValueError("Open the Studio window and wait for it to connect")
            key = args.get("view_id")
            if key is not None and not isinstance(key, str):
                raise ValueError("Invalid browser view identity")
            if key is None:
                if len(active) > 1:
                    if name == "studio.state":
                        return {"views": [{"view_id": key, "version": self.views[key][0]["version"]}
                                          for key in active]}
                    raise ValueError("Choose a view_id from studio.state")
                key = active[0]
            if key not in active:
                raise ValueError("Studio view is disconnected")
            state = self.views[key][0]
            if name == "studio.state":
                self.observed[key] = state["version"]
                return state
            if not args or key in self.pending:
                raise ValueError("Studio view already has a pending presentation")
            revision = args.get("version", self.observed.get(key))
            if revision != state["version"]:
                raise ValueError("Graph changed. Read studio.state again.")
            ids = {n["id"] for n in state["nodes"]}
            highlight = args.get("highlight", [])
            note = args.get("note", "")
            if (not isinstance(note, str) or len(note) > 1200
                    or not isinstance(highlight, list) or len(highlight) > 64
                    or args.get("view", "Architecture") not in VIEWS
                    or any(not isinstance(node, str) or node not in ids for node in highlight)
                    or ("id" in args and (not isinstance(args["id"], str) or args["id"] not in ids))):
                raise ValueError("Invalid view, note or UUID. Check studio.state")
            self.sequence += 1
            command = dict(args, seq=self.sequence, version=revision)
            receipt = queue.Queue(maxsize=1)
            self.pending[key] = (command, receipt)
        try:
            error, state = receipt.get(timeout=8)
            if error:
                raise ValueError(error)
            return state
        except queue.Empty:
            with self.lock:
                if self.pending.get(key, (None,))[0] is command:
                    del self.pending[key]
            raise ValueError("Browser did not acknowledge the view")

    def handle(self, request):
        method = request["method"]
        params = request.get("params", {})
        if method == "initialize":
            version = params.get("protocolVersion")
            if version not in ("2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"):
                version = "2025-11-25"
            return dict(protocolVersion=version, capabilities={"tools": {}},
                        serverInfo={"name": "graphc-studio", "version": "1"})
        if method == "ping":
            return {}
        if method == "tools/list":
            return {"tools": [schema(name) for name in TOOLS]}
        if method == "tools/call":
            try:
                value = self.present(params["name"], params.get("arguments", {}))
                return {"content": [{"type": "text", "text": json.dumps(value)}],
                        "isError": False}
            except (ValueError, KeyError, TypeError) as error:
                return {"content": [{"type": "text", "text": str(error)}], "isError": True}
        raise LookupError(method)

    def serve(self, server):
        try:
            for line in sys.stdin:
                reply = {"jsonrpc": "2.0", "id": None}
                try:
                    request = json.loads(line)
                    if "id" not in request:
                        continue
                    reply["id"] = request["id"]
                    reply["result"] = self.handle(request)
                except (ValueError, TypeError, AttributeError, LookupError) as error:
                    reply["error"] = {"code": -32601 if type(error) is LookupError else -32600,
                                      "message": str(error)}
                print(json.dumps(reply), flush=True)
        finally:
            server.shutdown()
