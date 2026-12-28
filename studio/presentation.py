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
    fields = {}
    if name == "studio.show":
        fields = {"id": {"type": "string"}, "view": {"type": "string", "enum": list(VIEWS)},
                  "highlight": {"type": "array", "items": {"type": "string"}, "maxItems": 64},
                  "note": {"type": "string", "maxLength": 1200}}
    return {"name": name, "description": TOOLS[name],
            "inputSchema": {"type": "object", "properties": fields,
                            "additionalProperties": False}}


class Presenter:
    def __init__(self):
        self.lock = threading.Lock()
        self.command = None
        self.state = None
        self.updated = 0
        self.sequence = 0
        self.receipts = queue.Queue()

    def poll(self, request):
        with self.lock:
            self.state = request["state"]
            self.updated = time.monotonic()
            if self.command and request.get("ack") == self.command["seq"]:
                self.receipts.put((self.command["seq"], request.get("error"), self.state))
                self.command = None
            return self.command or {}

    def present(self, name, args):
        with self.lock:
            if not self.state or time.monotonic() - self.updated > 10:
                raise ValueError("Open the Studio window and wait for it to connect")
            if name == "studio.state" and not args:
                return self.state
            if name != "studio.show" or not args or set(args) - set(schema(name)["inputSchema"]["properties"]):
                raise ValueError("Unknown presentation command or fields")
            ids = {n["id"] for n in self.state["nodes"]}
            highlight = args.get("highlight", [])
            note = args.get("note", "")
            if (not isinstance(note, str) or len(note) > 1200
                    or not isinstance(highlight, list) or len(highlight) > 64
                    or args.get("view", "Architecture") not in VIEWS
                    or any(key not in ids for key in highlight)
                    or ("id" in args and args["id"] not in ids)):
                raise ValueError("Invalid view, note or UUID. Check studio.state")
            self.sequence += 1
            self.command = dict(seq=self.sequence, version=self.state["version"], **args)
        try:
            while True:
                seq, error, state = self.receipts.get(timeout=8)
                if seq == self.sequence:
                    if error:
                        raise ValueError(error)
                    return state
        except queue.Empty:
            with self.lock:
                self.command = None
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
