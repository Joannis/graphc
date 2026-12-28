"""Editable decision promises for the local Studio browser and MCP clients."""

import hashlib
import json
import os
import secrets
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from presentation import Presenter

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
import promise as tool


RECORDING_LABELS = {
    "authenticated": "The person is signed in",
    "member": "The person belongs to the organization",
    "recording_grant": "The person has permission for this recording",
    "grant_current": "The permission is still valid",
}


def stamp(raw):
    return hashlib.sha256(raw).hexdigest()


def fields(data):
    return {key: data[key] for key in ("claim", "allow_when", "assumptions", "examples") if key in data}


def git(root, *args, **options):
    return subprocess.check_output(["git", "-C", root, *args], stderr=subprocess.PIPE,
                                   timeout=60, **options)


class Promises:
    def __init__(self, path, binary, fleet=None, agent=None):
        self.path = tool.inside_repo(tool.ROOT, path.resolve())
        self.binary = binary
        self.fleet = fleet
        self.agent = agent
        self.lock = threading.RLock()
        self.proposal = self.job = None
        self.last_status = 0
        self.reading_status = False
        self.read()

    def read(self):
        raw = self.path.read_bytes()
        return stamp(raw), tool.validate_promise(tool.decode_json(raw))

    def state(self):
        with self.lock:
            version, record = self.read()
            label = RECORDING_LABELS if record["id"] == "recording-access" else {}
            proposal = self.proposal if self.proposal and self.proposal["version"] == version else None
            return {"version": version, **fields(record), "id": record["id"], "owner": record["owner"],
                    "scope": record["scope"],
                    "inputs": [{"name": name, "label": label.get(name, name.replace("_", " ").capitalize())}
                               for name in record["inputs"]],
                    "proposal": proposal, "job": self.job, "assistant": self.agent is not None,
                    "fleet": self.fleet is not None}

    def editable(self, request):
        version, record = self.read()
        if request["version"] != version:
            raise ValueError("This promise was changed elsewhere. Reload it before applying your changes.")
        draft = fields(request["draft"])
        if record["format"] == "graphc.promise/1":
            if draft.get("examples"):
                record["format"] = "graphc.promise/2"
            else:
                draft.pop("examples", None)
        return tool.validate_promise(record | draft)

    def check(self, record):
        conflicts = tool.contradictions(record)
        if conflicts:
            return {"status": "contradiction", "conflicts": conflicts[:12], "total": len(conflicts)}
        path = tool.implementation_path(tool.ROOT, record)
        raw = path.read_bytes()
        result = tool.check_body(record, self.binary, tool.decode_json(raw))
        value = {"status": result["status"], "cases": 2 ** len(record["inputs"]),
                 "implementation": stamp(raw)}
        if "counterexample" in result:
            witness = result["counterexample"]
            if "inputs" in witness:
                value["example"] = {key: witness[key] for key in ("inputs", "actual", "expected")}
        return value

    def suggest(self, request):
        before = self.editable(request)
        message = request["message"]
        if not isinstance(message, str) or not 1 <= len(message.strip()) <= 2000:
            raise ValueError("Enter a description of up to 2,000 characters.")
        if self.agent is None:
            raise ValueError("The assistant is unavailable in this window.")
        context = {"request": message, "inputs": self.state()["inputs"], "current": fields(before)}
        answer = self.agent(context)
        if (not isinstance(answer, dict) or
                set(answer) != {"summary", "question", "claim", "allow_when", "assumptions", "examples"}
                or not all(isinstance(answer[key], str) and len(answer[key]) <= 2000
                           for key in ("summary", "question", "claim"))):
            raise ValueError("The assistant returned an invalid suggestion. Try rephrasing your request.")
        if answer["question"]:
            return {"question": answer["question"]}
        draft = fields(answer) | {"assumptions": before["assumptions"] + answer["assumptions"]}
        return self.propose(request["version"], draft, answer["summary"], "Assistant")

    def propose(self, version, draft, summary, source):
        with self.lock:
            record = self.editable({"version": version, "draft": draft})
            saved = self.read()[1]
            old_assumptions = set(saved["assumptions"])
            record["assumptions"] = [assumption if assumption in old_assumptions or assumption.startswith("AI assumption: ")
                                     else "AI assumption: " + assumption
                                     for assumption in record["assumptions"]]
            if not isinstance(summary, str) or not 1 <= len(summary.strip()) <= 2000:
                raise ValueError("Describe what the proposed rule changes.")
            proposal = {"id": secrets.token_hex(12), "version": version, "draft": fields(record),
                        "summary": summary, "source": source, "check": self.check(record)}
            self.proposal = proposal
            return proposal

    def save(self, request):
        with self.lock:
            record = self.editable(request)
            raw = (json.dumps(record, indent=2, ensure_ascii=False) + "\n").encode()
            with tempfile.NamedTemporaryFile(dir=self.path.parent, delete=False) as handle:
                temporary = Path(handle.name)
                try:
                    handle.write(raw)
                    handle.flush()
                    temporary.chmod(self.path.stat().st_mode & 0o777)
                    if self.read()[0] != request["version"]:
                        raise ValueError("This promise was changed elsewhere. Reload it before saving.")
                    os.replace(temporary, self.path)
                finally:
                    temporary.unlink(missing_ok=True)
            self.proposal = None
            return stamp(raw), record

    def apply(self, request):
        with self.lock:
            chosen = request.get("proposal")
            if chosen:
                proposal = self.proposal
                if not proposal or proposal["id"] != chosen or proposal["version"] != request["version"]:
                    raise ValueError("This suggestion has changed. Review the latest proposal before applying it.")
                request = request | {"draft": proposal["draft"]}
            record = self.editable(request)
            if request.get("request_update") is not True:
                version, _ = self.save(request)
                return {"version": version}
            if not self.fleet:
                raise ValueError("Fleet is unavailable in this window.")
            check = self.check(record)
            if check["status"] not in ("proven", "disproven"):
                raise ValueError("Resolve the contradictions or incomplete check before requesting a code update.")
            if check["status"] == "proven":
                version, _ = self.save(request)
                return {"version": version, "check": check}
            if self.job and self.job["status"] == "sending":
                raise ValueError("A request is already being sent. Try again when it is queued.")
            root = tool.ROOT
            base = git(root, "rev-parse", "HEAD").decode().strip()
            source = record["implementation"]
            for name in (source, tool.TOOL, "examples/agent.py"):
                try:
                    committed = git(root, "show", f"{base}:{name}")
                except subprocess.CalledProcessError:
                    raise ValueError("This checkout needs a committed Fleet baseline. Ask the workspace owner to set it up.") from None
                if committed != (root / name).read_bytes():
                    raise ValueError("The Fleet baseline changed. Ask the workspace owner to update it before sending.")
            if stamp(git(root, "show", f"{base}:{source}")) != check["implementation"]:
                raise ValueError("The implementation changed during the check. Please try again.")
            version, _ = self.save(request)
            self.job = {"id": secrets.token_hex(12), "status": "sending", "version": version}
            threading.Thread(target=self.send_request,
                             args=(self.job["id"], base, record), daemon=True).start()
            return {"version": version, "check": check, "job": self.job}

    def send_request(self, request_id, base, record):
        try:
            root = tool.ROOT
            relative = self.path.relative_to(root).as_posix()
            with tempfile.TemporaryDirectory(prefix="studio-promise-") as directory:
                checkout = Path(directory).resolve() / "checkout"
                git(root, "clone", "--quiet", "--shared", "--no-checkout", root, checkout)
                git(checkout, "checkout", "--quiet", "--detach", base)
                path = tool.inside_repo(checkout, relative)
                if path != checkout / relative:
                    raise ValueError("the saved promise must use a regular file in the Fleet checkout")
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(record, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
                git(checkout, "add", "--", relative)
                tree = git(checkout, "write-tree").decode().strip()
                date = git(checkout, "show", "-s", "--format=%aI", base).decode().strip()
                names = {f"GIT_{role}_{key}": value for role in ("AUTHOR", "COMMITTER")
                         for key, value in (("NAME", "GraphC Studio"), ("EMAIL", "studio@graphc.local"),
                                            ("DATE", date))}
                revision = git(checkout, "commit-tree", tree, "-p", base,
                               "-m", f"Apply promise {record['id']} ({tool.digest(record)})",
                               env=os.environ | names).decode().strip()
                git(checkout, "checkout", "--quiet", "--detach", revision)
                result = tool.submit_checkout(checkout, revision, relative, record, self.binary, self.fleet)
            status = {"status": result["status"]}
            if result["status"] == "queued":
                status |= {"goal": result["fleet"]["goal"], "task": result["fleet"]["tasks"][0]}
        except (ValueError, OSError, AssertionError, subprocess.SubprocessError) as error:
            print(f"Studio Fleet request: {error}", file=sys.stderr, flush=True)
            status = {"status": "error", "message": "Fleet could not accept this request. You can try again."}
        with self.lock:
            if self.job["id"] == request_id:
                self.job |= status
                self.last_status = 0

    def track(self):
        with self.lock:
            if (not self.job or self.job["status"] not in ("queued", "working", "reviewing", "recovering")
                    or self.reading_status or time.monotonic() - self.last_status < 12):
                return
            self.reading_status = True
            self.last_status = time.monotonic()
            threading.Thread(target=self.refresh_status, args=(self.job.copy(),), daemon=True).start()

    def refresh_status(self, job):
        try:
            goal = tool.run_json(["python3.12", "-B", "-m", "fleet.client", "status", job["goal"]],
                                 cwd=self.fleet, timeout=30)
            task = next(item for item in goal["tasks"] if item["id"] == job["task"])
            status = task["state"]
            if status == "running":
                status = "working"
            elif status in ("review", "reviewing", "integrating"):
                status = "reviewing"
            update = {"status": status, "status_unavailable": False}
        except (ValueError, KeyError, OSError, StopIteration, subprocess.SubprocessError):
            update = {"status_unavailable": True}
        with self.lock:
            if self.job["id"] == job["id"]:
                self.job |= update
            self.reading_status = False

    def dispatch(self, op, request):
        if op == "load":
            if request.get("track") is True:
                self.track()
            return self.state()
        if op == "check":
            return self.check(self.editable(request))
        if op == "suggest":
            return self.suggest(request)
        if op == "apply":
            return self.apply(request)
        raise ValueError("Unknown promise action.")


def ask_codex(context):
    names = [entry["name"] for entry in context["inputs"]]
    row_schema = {"type": "object", "properties": {name: {"type": ["boolean", "null"]} for name in names},
                  "required": names, "additionalProperties": False}
    example_schema = {"type": "object", "properties": {"name": {"type": "string"}, "when": row_schema,
                      "allow": {"type": "boolean"}}, "required": ["name", "when", "allow"],
                      "additionalProperties": False}
    fields = {"summary": {"type": "string"}, "question": {"type": "string"},
              "claim": {"type": "string"}, "allow_when": {"type": "array", "items": row_schema},
              "assumptions": {"type": "array", "items": {"type": "string"}},
              "examples": {"type": "array", "items": example_schema}}
    schema = {"type": "object", "properties": fields, "required": list(fields), "additionalProperties": False}
    prompt = (
        "You translate a person's product idea into a proposed change to one decision form. "
        "Use only the supplied data. Every row allows the action if all non-null conditions match. "
        "Rows are alternatives. Null means either value. No rows means deny all. "
        "Keep unaffected behavior and existing examples unless the person explicitly changes them. "
        "In assumptions, write each new fact you inferred about the product or its environment, "
        "using a concrete sentence. Return an empty list when you make no new assumptions. "
        "Add examples for explicitly requested allow or block situations. Keep contradictory examples so they "
        "can be reviewed. If the intent requires new inputs or a decision the person has not made, "
        "ask one short question in question and return the current rule. Otherwise set question to empty. "
        "Write the updated claim and a plain-language summary.\n\n" + json.dumps(context)
    )
    with tempfile.TemporaryDirectory(prefix="studio-promise-ai-") as directory:
        work = Path(directory)
        schema_path, reply = work / "schema.json", work / "reply.json"
        schema_path.write_text(json.dumps(schema), encoding="utf-8")
        try:
            subprocess.run(
                ["codex", "-a", "never", "exec", "--ephemeral", "--ignore-user-config", "--ignore-rules",
                 "--no-subagents", "--no-read-memories", "--web-search", "disabled", "--sandbox", "read-only",
                 "--disable", "shell_tool", "--disable", "unified_exec",
                 "--skip-git-repo-check", "--output-schema", schema_path, "--output-last-message", reply, "-"],
                input=prompt, text=True, cwd=work, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                timeout=110, check=True)
            answer = tool.read_json(reply)
        except (OSError, ValueError, subprocess.SubprocessError):
            raise ValueError("The AI assistant could not respond. Check that Codex is signed in and try again.") from None
    answer["allow_when"] = [omit_nulls(row) for row in answer["allow_when"]]
    for example in answer["examples"]:
        example["when"] = omit_nulls(example["when"])
    return answer


def omit_nulls(row):
    return {name: value for name, value in row.items() if value is not None}


class PromiseMCP(Presenter):
    def __init__(self, promises):
        self.promises = promises

    def handle(self, request):
        method = request["method"]
        if method == "initialize":
            return {"protocolVersion": "2025-11-25", "capabilities": {"tools": {}},
                    "serverInfo": {"name": "graphc-promises", "version": "1"}}
        if method == "ping":
            return {}
        if method == "tools/list":
            row = {"type": "object", "additionalProperties": {"type": "boolean"}}
            example = {"type": "object", "properties": {"name": {"type": "string"}, "when": row,
                       "allow": {"type": "boolean"}}, "additionalProperties": False,
                       "required": ["name", "when", "allow"]}
            draft = {"type": "object", "properties": {"claim": {"type": "string"},
                     "allow_when": {"type": "array", "items": row},
                     "assumptions": {"type": "array", "items": {"type": "string"}},
                     "examples": {"type": "array", "items": example}},
                     "required": ["claim", "allow_when"], "additionalProperties": False}
            editable = {"version": {"type": "string"}, "draft": draft}
            tools = {
                "promise.read": ("Read the open promise, its input labels, revision and Fleet status.", {}),
                "promise.check": ("Check proposed conditions without changing the open form.", editable),
                "promise.propose": ("Show checked changes in the browser for the owner to apply.",
                                    editable | {"summary": {"type": "string"}}),
            }
            return {"tools": [{"name": name, "description": description,
                               "inputSchema": {"type": "object", "properties": properties,
                                               "required": list(properties), "additionalProperties": False}}
                              for name, (description, properties) in tools.items()]}
        if method == "tools/call":
            params = request["params"]
            args = params.get("arguments", {})
            try:
                name = params["name"]
                if name == "promise.read":
                    self.promises.track()
                    value = self.promises.state()
                elif name == "promise.check":
                    value = self.promises.dispatch("check", args)
                elif name == "promise.propose":
                    value = self.promises.propose(args["version"], args["draft"], args["summary"], "Connected assistant")
                else:
                    raise ValueError("Unknown promise tool.")
                return {"content": [{"type": "text", "text": json.dumps(value)}],
                        "structuredContent": value, "isError": False}
            except (ValueError, KeyError, TypeError, OSError, AssertionError, subprocess.SubprocessError) as error:
                return {"content": [{"type": "text", "text": str(error)}], "isError": True}
        raise LookupError(method)
