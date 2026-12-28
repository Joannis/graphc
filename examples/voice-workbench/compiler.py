"""Compile one model proposal into a tested, isolated browser application."""

import html
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import tempfile
import uuid

from fractal import fractal

HERE = Path(__file__).resolve().parent
TYPES = ("i64", "bool", "f64")
ARITY = {
    "arg": 1, "literal": 2, "if": 3, "not": 1,
    **dict.fromkeys(("add", "sub", "mul", "div", "rem", "eq", "ne", "lt", "le",
                     "gt", "ge", "and", "or"), 2),
}
PREVIEW_FILES = {
    "index.html": "text/html; charset=utf-8",
    "app.css": "text/css; charset=utf-8",
    "app.mjs": "text/javascript; charset=utf-8",
    "call.mjs": "text/javascript; charset=utf-8",
    "worker.mjs": "text/javascript; charset=utf-8",
    "fractal-field.mjs": "text/javascript; charset=utf-8",
    "graphc.mjs": "text/javascript; charset=utf-8",
    "manifest.json": "application/json",
    "app.wasm": "application/wasm",
}


class BuildError(Exception):
    pass


def run(argv, *, cwd=None, data=None, timeout=90, drop=False, env=None):
    if drop and os.geteuid() == 0:
        argv = ["setpriv", "--reuid=65534", "--regid=65534", "--clear-groups",
                "--no-new-privs", "--inh-caps=-all", "--ambient-caps=-all",
                "--bounding-set=-all", "--", *argv]
    with subprocess.Popen(argv, cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, start_new_session=True, env=env) as process:
        try:
            stdout, stderr = process.communicate(data, timeout=timeout)
        except subprocess.TimeoutExpired as exc:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.communicate()
            raise BuildError(f"Local subprocess exceeded its {timeout}-second deadline.") from exc
    if process.returncode:
        diagnostic = (stderr + b"\n" + stdout).decode(errors="replace").strip()
        raise BuildError(diagnostic[-2500:] or f"Subprocess exited with {process.returncode}.")
    return stdout


def encoded(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False).encode()


def scalar(value, kind):
    if kind == "i64":
        if isinstance(value, str) and re.fullmatch(r"-?(?:0|[1-9][0-9]{0,18})", value):
            value = int(value)
        if type(value) is int and -(2**63) <= value < 2**63:
            return value
    elif kind == "bool" and type(value) is bool:
        return value
    elif kind == "f64" and type(value) in (float, int) and abs(value) <= 1.7976931348623157e308:
        return float(value)
    raise BuildError(f"Expected a {kind} value.")


def expression(node, nargs, depth=0):
    if depth > 32:
        raise BuildError("GraphC expression nesting exceeds 32.")
    if type(node) is bool or type(node) is int:
        return node if type(node) is bool else scalar(node, "i64")
    if not isinstance(node, list) or not node or not isinstance(node[0], str):
        raise BuildError("Expected a GraphC scalar expression.")
    op, *args = node
    if len(args) != ARITY.get(op):
        raise BuildError(f"Unsupported GraphC operator or wrong operand count for {op}.")
    if op == "arg":
        if type(args[0]) is not int or not 0 <= args[0] < nargs:
            raise BuildError("GraphC argument index is outside the parameter list.")
        return node
    if op == "literal":
        if args[0] not in TYPES:
            raise BuildError("Unsupported GraphC literal type.")
        return [op, args[0], scalar(args[1], args[0])]
    return [op, *(expression(arg, nargs, depth + 1) for arg in args)]


def proposal(data):
    if not isinstance(data, dict):
        raise BuildError("The builder must return a JSON object.")
    if "template" in data:
        if data["template"] != "fractal":
            raise BuildError("Unsupported browser template.")
        return fractal_proposal(data)
    fields = {}
    for key, limit in (("title", 100), ("html", 24_000), ("css", 24_000), ("js", 24_000)):
        value = data.get(key)
        if not isinstance(value, str) or len(value) > limit or (key != "css" and not value.strip()):
            raise BuildError(f"Supply a valid {key} string.")
        fields[key] = value.strip()
    params, result, tests = (data.get(key) for key in ("params", "result", "cases"))
    if not isinstance(params, list) or len(params) > 16 or any(t not in TYPES for t in params):
        raise BuildError("Use up to 16 parameters of type i64, bool or f64.")
    if result not in TYPES:
        raise BuildError("Use an i64, bool or f64 result.")
    if not isinstance(tests, list) or not (1 if not params else 2) <= len(tests) <= 24:
        raise BuildError("Supply 2–24 test cases with distinct inputs, or one for a zero-argument function.")
    cases = []
    for case in tests:
        args = case.get("args") if isinstance(case, dict) else None
        if not isinstance(args, list) or len(args) != len(params):
            raise BuildError("Each test needs an argument array matching the signature.")
        cases.append({
            "args": [scalar(v, t) for v, t in zip(args, params)],
            "expected": scalar(case.get("expected"), result),
        })
    if not params:
        if any(case["expected"] != cases[0]["expected"] for case in cases):
            raise BuildError("A zero-argument GraphC function has one result. "
                             "Use one expected value or add GraphC inputs for distinct cases.")
        cases = cases[:1]
    elif len({tuple(case["args"]) for case in cases}) != len(cases):
        raise BuildError("GraphC test cases need distinct input values with one result per input.")
    body = data.get("body")
    # Dory's expression tuning may wrap the single result in a one-expression block.
    if isinstance(body, list) and len(body) == 1 and isinstance(body[0], list):
        body = body[0]
    return dict(fields, params=params, result=result, body=expression(body, len(params)),
                cases=cases, template=None)

def fractal_proposal(config):
    if set(config) - {"template", "title", "initial"}:
        raise BuildError("A fractal template accepts a title and an initial fractal.")
    try:
        data = fractal(config)
    except ValueError as exc:
        raise BuildError(str(exc)) from exc
    title = data["title"]
    if not isinstance(title, str) or not title.strip() or len(title) > 100:
        raise BuildError("Supply a valid title string.")
    web = HERE / "web"
    initial = data.pop("initial")
    return dict(data, template="fractal",
                html=(web / "fractal.html").read_text(),
                css=(web / "fractal.css").read_text(),
                js=f"const initialFractal = {json.dumps(initial)};\n" +
                    (web / "fractal.mjs").read_text())


def graph_batch(data, entry):
    helpers = []
    if data["template"] == "fractal":
        helpers.append({"op": "graph.create", "args": {
            "id": "$escape", "name": "escape_pixel", "kind": "function", "payload": data["helper"],
        }})
        helpers.extend({"op": "graph.add_test", "args": {
            "subject": "$escape", "args": [0.0, 0.0, coefficient, 0.0], "expected": expected,
        }} for coefficient, expected in ((2.0, 2), (3.0, 1)))
    return {"changes": [
        *helpers,
        {"op": "graph.create", "args": {"id": entry, "name": "app_logic", "kind": "function",
                                       "payload": {
                                           "interface": {"params": data["params"], "result": data["result"]},
                                           "effects": [], "body": data["body"],
                                       }}},
        *({"op": "graph.add_test", "args": {"subject": entry, **case}} for case in data["cases"]),
    ]}


def browser_cases(data):
    def browser_value(kind, value):
        return str(value) if kind == "i64" else value
    return [{"args": [browser_value(t, v) for t, v in zip(data["params"], test["args"])],
             "expected": browser_value(data["result"], test["expected"])} for test in data["cases"]]


def install_ui(site, data):
    title = html.escape(data["title"])
    (site / "index.html").write_text(
        f'<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" '
        f'content="width=device-width,initial-scale=1"><title>{title}</title>'
        '<link rel="stylesheet" href="./app.css"><body>\n' + data["html"] +
        '\n<script type="module" src="./app.mjs"></script></body></html>\n', encoding="utf-8")
    (site / "app.css").write_text(data["css"], encoding="utf-8")
    (site / "app.mjs").write_text('import {graph} from "./call.mjs";\n' + data["js"], encoding="utf-8")
    shutil.copyfile(HERE / "web/call.mjs", site / "call.mjs")
    if data["template"] == "fractal":
        shutil.copyfile(HERE / "web/fractal-field.mjs", site / "fractal-field.mjs")


def build(data, state, build_id, report=lambda message: None, *, approved_spec=None):
    data = proposal(data)
    entry = str(uuid.uuid4())
    graphc = os.environ.get("GRAPHC_BIN", "graphc")
    with tempfile.TemporaryDirectory(prefix="draft-", dir=state) as temp:
        work = Path(temp)
        if os.geteuid() == 0:
            os.chown(work, 65534, 65534)
        db, site = work / "graph.sqlite", work / "site"
        report("Running GraphC’s native tests")
        applied = json.loads(run([graphc, "apply", str(db), "--allow-spec-changes", "--policy",
                                  "tested", "--no-cache"], cwd=work, data=encoded(graph_batch(data, entry)),
                                 drop=True))
        if not applied.get("ok"):
            raise BuildError("GraphC rejected the tested policy.")
        report("Compiling and checking WebAssembly")
        run([graphc, "build", str(db), "--root", entry, "--policy", "tested", "--wasm", str(site)],
            cwd=work, drop=True)
        run(["node", str(HERE / "wasm_check.mjs"), str(site),
             "array" if data["template"] == "fractal" else data["result"]],
            cwd=work, data=encoded(browser_cases(data)), drop=True)
        # Syntax-check the generated ES module without evaluating it on the device.
        install_ui(site, data)
        run(["node", "--check", str(site / "app.mjs")], cwd=work, drop=True)
        (site / "source.json").write_bytes(encoded({
            "format": "graphc.voice-workbench.source/1",
            "approved_spec": approved_spec,
            "browser_source": data,
            "graph": graph_batch(data, entry),
        }))
        if os.geteuid() == 0:
            for file in site.iterdir():
                os.chown(file, 0, 0)
                file.chmod(0o444)
            os.chown(site, 0, 0)
            site.chmod(0o755)
        dest = state / "previews" / build_id
        site.rename(dest)
        metadata = {"id": build_id, "title": data["title"], "cases": len(data["cases"])}
        pointer = state / "latest.tmp"
        pointer.write_bytes(encoded(metadata))
        pointer.replace(state / "latest.json")
        return metadata
