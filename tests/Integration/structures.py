"""Structured data must survive the MCP, persistent, worker, command and C boundaries."""
import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile

from native_program import native

cli, mcp, examples, cc, cxx = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client

changes = json.loads((Path(examples) / "reading.json").read_text())["changes"]
reading = changes[0]["args"]["id"]
spec = changes[0]["args"]["payload"]["interface"]
outcome = spec["result"]
repack = "31000000-0000-4000-8000-000000000005"
forces = "31000000-0000-4000-8000-000000000006"
arg = ["arg", 0]


def create(identity, name, params, result, body):
    return {"op": "graph.create", "args": {"id": identity, "name": name, "kind": "function",
            "payload": {"interface": {"params": params, "result": result}, "effects": [], "body": body}}}


def graph(*args):
    command = [cli, *args]
    p = subprocess.run(command, capture_output=True, timeout=60, text=True)
    assert p.returncode == 0 and not p.stderr, (p.returncode, command, p.stdout, p.stderr)
    return json.loads(p.stdout)


def get(row):
    values, i = row
    if i < 0 or i >= len(values):
        return {"error": "missing"}
    if not values[i]["enabled"]:
        return {"error": "disabled"}
    return {"ok": values[i]["value"]}


rng = random.Random(65810)
low, high = -(2**63), 2**63 - 1
rows = [[[{"value": rng.randint(low, high), "enabled": bool(rng.randint(0, 1))}
          for _ in range(3)], rng.randint(-1, 3)] for _ in range(120)]
rows += [[changes[1]["args"]["args"][0], i] for i in [low, high, 0, 1, 2]]
expected = list(map(get, rows))
payloads = [{"ok": low}, {"ok": 0}, {"ok": high}, {"error": "missing"}, {"error": "disabled"}]
wrapped = [{"flag": "ok" in payload, "output": payload} for payload in payloads]

with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "readings.sqlite"
    with Client(mcp, db, "--structured-only", "--policy", "critical") as client:
        call = client.call
        assert call("describe", topic="types")["max_slots"] == 64
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=changes)
        committed = call("commit", tx=tx)
        assert committed["ok"] and committed["stats"]["test_executions"] == 2, committed
        assert call("execute", id=reading, inputs=rows)["results"] == expected
        bad_values = rows[0][0][:2]
        assert call("execute", id=reading, args=[bad_values, 1], error=True)["error"] == "type"
        tx = call("begin")["tx"]
        call("add_test", tx=tx, subject=reading, args=rows[0], expected=expected[0])
        assert call("add_test", tx=tx, subject=reading, args=rows[0],
                    expected={"error": "no"}, error=True)["error"] == "type"
        stats = call("commit", tx=tx)["stats"]
        assert stats["compilation_executions"] == stats["verification_executions"] == 0
        assert stats["test_executions"] == 1
    assert graph("verify", db, "--policy", "critical")["stats"]["query_executions"] == 0

    with Client(mcp, db, "--structured-only") as client:
        call = client.call
        wrap = {"record": {"flag": "bool", "output": outcome}}
        # Copying the tag into a second field does not handle the Result.
        unchecked = create(repack, "repack", [outcome], wrap,
                           ["record", {"flag": ["is_ok", arg], "output": arg}])
        rejected = call("preview", changes=[unchecked], error=True)
        assert rejected["error"] == "unchecked_result", rejected
        assert rejected["location"]["path"] == "/1/output", rejected
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[
            create(repack, "repack", [outcome], wrap,
                   ["if", ["is_ok", arg],
                    ["record", {"flag": True, "output": arg}],
                    ["record", {"flag": False, "output": arg}]]),
            create(forces, "force", [outcome], "i64", ["unwrap", arg])])
        call("commit", tx=tx)
        assert call("execute", id=repack, inputs=[[value] for value in payloads])["results"] == wrapped
        assert call("execute", id=forces, args=[{"error": "missing"}], error=True)["error"] == "variant"
    for opt in (0, 2):
        binary = root / f"reading-{opt}"
        build = graph("build", db, "--entry", "reading", "--exe", binary, *(["-O2"] if opt else []))
        assert build["ok"] and build["units"] == 1
        for row, wanted in zip(rows, expected):
            assert json.loads(native(binary, *map(json.dumps, row))) == wanted
        assert graph("run", db, "--entry", "reading", "--", *map(json.dumps, rows[0]))["result"] == expected[0]

    values = json.dumps(rows[-1][0])
    assert json.loads(native(binary, values.replace("value", r"v\u0061lue"), "2")) == expected[-1]
    for wrong in [
        "", "[]", "true", "[{}, {}, {}]", values + "x", values[:-1] + ",]",
        values.replace("enabled", "x"), values.replace("true", "1"),
        values.replace("-12", "9223372036854775808"), values.replace("-12", "012"),
        values.replace("-12", "-9223372036854775809"), values.replace("-12", "1e2"),
        values.replace('"enabled"', '"value"'), values.replace('"enabled"', r'"v\u0061lue"'),
        *[values[:i] for i in range(0, len(values), 4)]]:
        assert json.loads(native(binary, wrong, 1, status=1)) == {
            "error": "argument", "index": 0, "expected": "array"}

    program = root / "repack"
    graph("build", db, "--root", repack, "--exe", program)
    for payload, wanted in zip(payloads, wrapped):
        output = native(program, json.dumps(payload))
        assert json.loads(output) == wanted
    for invalid in ['{}', '{"ok":1,"error":"disabled"}', '{"ok":true}', '{"error":"invalid"}',
                    '{"error":1}', '{"error":"missing\\u0000"}', '{"error":"\\u', '{"ok": +1}']:
        assert json.loads(native(program, invalid, status=1))["error"] == "argument"
    force = root / "force"
    graph("build", db, "--entry", "force", "--exe", force)
    assert json.loads(native(force, '{"error":"disabled"}', status=2)) == {
        "error": "variant", "node": forces, "site": 1}

    out = root / "export"
    graph("build", db, "--out", out)
    header, *units = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    read, pack, unwrap = units
    assert read["entry"].startswith("frame_graphc_fn_")
    assert read["c_result"] == pack["c_params"][0] == unwrap["c_params"][0]
    objects = [out / u["file"] for u in units]
    guards = root / "guards.o"
    subprocess.run([cc, "-std=c11", "-c", out / header["guards"], "-o", guards], check=True)
    for compiler, std, ext in [(cc, "c11", "c"), (cxx, "c++20", "cpp")]:
        adapter = out / f"app.{ext}"
        adapter.write_text(f'''#include "graphc.h"
#include <stdio.h>
int main(void) {{
  {read["c_params"][0]} input;
  for (int i = 0; i < 3; ++i) {{
    input.items[i].f_enabled = i == 2;
    input.items[i].f_value = 40 + i;
  }}
  {read["c_result"]} no = {read["c_function"]}(input, 1);
  if (no.ok || no.error != 1) return 3;
  no.value = 100;
  {pack["c_result"]} bad = {pack["c_function"]}(no);
  if (bad.f_flag || bad.f_output.ok || bad.f_output.value || bad.f_output.error != 1) return 4;
  {read["c_result"]} yes = {read["c_function"]}(input, 2);
  yes.error = no.error;
  {pack["c_result"]} good = {pack["c_function"]}(yes);
  if (!good.f_flag || !good.f_output.ok || good.f_output.value != 42 || good.f_output.error) return 5;
  printf("%lld\\n", (long long){unwrap["c_function"]}(yes));
  return 0;
}}
''')
        app = root / f"app-{ext}"
        subprocess.run([compiler, "-std=" + std, "-Wall", "-Wextra", "-Werror", adapter,
                        guards, *objects, "-o", app], check=True)
        assert native(app) == "42"
