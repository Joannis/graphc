"""Exercise bounded values across the worker, standalone command and exported C ABI."""

import json
import math
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, server, examples, cc, cxx = sys.argv[1:]
sys.path.insert(0, examples)
from agent import ARG, Client


def graph(*args):
    p = subprocess.run([cli, *args], check=False, capture_output=True, timeout=60, text=True)
    assert p.returncode == 0 and not p.stderr, (args, p.returncode, p.stdout, p.stderr)
    return json.loads(p.stdout)


def binary32(n):
    return struct.unpack("f", struct.pack("f", n))[0]


integer_types = [f"{prefix}{bits}" for prefix in ("i", "u") for bits in (8, 16, 32, 64)]
numbers = {"record": {t: t for t in integer_types}}
reading = {"record": {"label": {"string": 5}, "slope": "f32", "value": "u64"}}
rows = {"vector": {"ok": reading, "error": {"string": 4}}, "capacity": 2}
text = {"string": 32}
types = {
    "numbers": numbers,
    "rows": rows,
    "text": text,
    **{t: t for t in [*integer_types, "f32", "f64"] if t != "i64"},
}
maximum = 2**64 - 1
limits = {}
for t in integer_types:
    bits = int(t[1:])
    low = -(2 ** (bits - 1)) if t.startswith("i") else 0
    limits[t] = low, low + 2**bits - 1


def seed(db):
    ids = {}
    with Client(server, db, "--structured-only") as agent:
        call = agent.call
        tx = call("begin")["tx"]

        def create(name, params, result, body, effects=()):
            payload = {
                "interface": {"params": params, "result": result},
                "body": body,
                "effects": effects,
            }
            ids[name] = call("create", tx=tx, kind="function", name=name, payload=payload)["id"]

        for name, descriptor in types.items():
            create(name, [descriptor], descriptor, ARG)
        create("add_point", [text, "i64"], text, ["append", ARG, ["arg", 1]])
        create("square", ["f32"], "f32", ["mul", ARG, ARG])
        create("initial", [text], "i64", ["emit", ["at", ARG, 0]], ["output"])
        assert call("commit", tx=tx)["ok"]
    return ids


def commands(root, db, ids):
    programs = {}
    for name in ("numbers", "u64", "f32", "f64", "text", "rows", "add_point", "square", "initial"):
        programs[name] = root / name
        graph("build", db, "-O2", "--root", ids[name], "--exe", programs[name])

    controls = "".join(map(chr, range(32)))
    boundaries = [0, 0x7F, 0x80, 0x7FF, 0x800, 0xD7FF, 0xE000, 0xFFFF]
    planes = range(0x10000, 0x110000, 0x10000)
    unicode = "".join(map(chr, [*boundaries, *planes, 0x10FFFF]))
    full = "🍃" * 32
    sample = {"ok": {"label": "a\x00🍃", "slope": -3.25, "value": maximum}}
    cases = {
        "numbers": [{t: limits[t][i] for t in integer_types} for i in range(2)],
        "u64": [0, 2**63, maximum],
        "rows": [[], [sample], [{"error": "🐟"}, sample]],
        "text": ["", controls, '"\\/\b\f\n\r\t', unicode, full, "e\u0301", "\ufeffa"],
        "f32": [-0.0, 0.1, 2**-149, 2**-150, 2**24 + 1, maximum, 1 + 2**-24],
        "f64": [-0.0, 5e-324, 1.7976931348623157e308, maximum, -(2**63), 1.1],
    }
    with Client(server, db, "-O2", "--structured-only") as agent:
        for name, values in cases.items():
            oracle = values
            if name in ("f32", "f64"):
                convert = binary32 if name == "f32" else float
                oracle = [convert(v) if v else 0.0 for v in values]
            result = agent.call("execute", id=ids[name], inputs=[[v] for v in values])
            assert result["results"] == oracle, (name, result)
            for value, expected in zip(values, oracle, strict=True):
                arg = json.dumps(value)
                actual = json.loads(native(programs[name], arg))
                assert actual == expected, (name, arg, actual, expected)
                if name in ("f32", "f64") and not expected:
                    assert math.copysign(1, actual) == 1
                if name == "text":
                    assert (
                        json.loads(native(programs[name], json.dumps(value, ensure_ascii=False)))
                        == value
                    )
        # A binary64 intermediate would erase the low bit, changing which
        # binary32 value the integer rounds to at this midpoint.
        n = 2**63 + 2**39 + 1
        values = [n, float(n), -(2**62 + 2**38 + 1)]
        expected = [2**63 + 2**40, 2**63, -(2**62 + 2**39)]
        observed = agent.call("execute", id=ids["f32"], inputs=[[v] for v in values])
        assert observed["results"] == expected
        for value, wanted in zip(values, expected, strict=True):
            assert json.loads(native(programs["f32"], json.dumps(value))) == wanted

    def reject(name, arg, expected=None):
        assert json.loads(native(programs[name], arg, status=1)) == {
            "error": "argument",
            "expected": expected or name,
            "index": 0,
        }, (name, arg)

    for t, (low, high) in limits.items():
        for invalid in [low - 1, high + 1, 1.0, True]:
            reject("numbers", json.dumps({**cases["numbers"][0], t: invalid}), "record")
    for invalid in [-1, 2**64, "1e2", "1.0", "012", "+1", "0x1", "1x"]:
        reject("u64", invalid)
    for name in ("f32", "f64"):
        for invalid in [
            "NaN",
            "-Inf",
            "0x1p0",
            "1e309",
            "1e-500",
            "1e+",
            ".1",
            "1.",
            "01.0",
            "1.5x",
            "--1",
            "true",
            maximum + 1,
            -(2**63) - 1,
        ]:
            reject(name, invalid)
    midpoint = float.fromhex("0x1.ffffffp127")
    for sign in (-1, 1):
        reject("f32", str(sign * midpoint))
        rounded = native(programs["f32"], str(sign * math.nextafter(midpoint, 0)))
        assert json.loads(rounded) == sign * float.fromhex("0x1.fffffep127")
    assert json.loads(native(programs["text"], r'"\/\u0000\ud83c\udf43"')) == "/\x00🍃"
    for invalid in [
        '""x',
        '"a\nb"',
        r'"\q"',
        r'"\ud800"',
        r'"\udc00"',
        r'"\udbff\u0041"',
        r'"\u00x0"',
        json.dumps(full + "x"),
        *[r'"\ud800\udf00"'[:n] for n in range(14)],
    ]:
        reject("text", invalid, "string")
    for invalid in [
        b"\x80",
        b"\xc0\x80",
        b"\xed\xa0\x80",
        b"\xf4\x90\x80\x80",
        b"\xe0\x80\x80",
        b"\xf0\x80\x80\x80",
        b"\xf5\x80\x80\x80",
        b"\xe1\x80",
    ]:
        reject("text", os.fsdecode(b'"' + invalid + b'"'), "string")
    for invalid in [
        "[",
        "[1]",
        "[,]",
        '[{"error":"x"},]',
        '[{"error":"extra"}]',
        json.dumps([sample] * 3),
    ]:
        reject("rows", invalid, "vector")

    assert json.loads(native(programs["add_point"], '"hi"', 0x1F343)) == "hi🍃"
    assert native(programs["initial"], '"a"', raw=True, data=b"") == b"a"
    for name, args, reason in [
        ("add_point", [json.dumps(full), 65], "capacity"),
        ("add_point", ['""', 0xD800], "unicode"),
        ("square", ["1e30"], "numeric"),
    ]:
        assert json.loads(native(programs[name], *args, status=2)) == {
            "error": reason,
            "node": ids[name],
            "site": 1,
        }


def embedding(root, db, ids):
    out = root / "export"
    built = graph("build", db, "-O2", "--out", out)
    fresh = root / "fresh"
    rebuilt = graph("build", db, "-O2", "--no-cache", "--out", fresh)
    assert rebuilt["artifact"] == built["artifact"]
    assert (out / "graphc.h").read_bytes() == (fresh / "graphc.h").read_bytes()
    header, *units = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    by_id = {unit["id"]: unit for unit in units}
    names = {name: by_id[uid]["c_function"] for name, uid in ids.items()}
    for name, descriptor in types.items():
        unit = by_id[ids[name]]
        assert unit["entry"].startswith("frame_graphc_fn_")
        assert unit["c_params"] == [unit["c_result"]]
        if isinstance(descriptor, str):
            expected = {"f32": "float", "f64": "double"}.get(name)
            if not expected:
                expected = ("u" if name.startswith("u") else "") + f"int{name[1:]}_t"
            assert unit["c_result"] == expected
    guards = root / "guards.o"
    warnings = ["-Wall", "-Wextra", "-Werror"]
    subprocess.run(
        [cc, "-std=c11", *warnings, "-c", out / header["guards"], "-o", guards], check=True
    )
    for compiler, standard, ext in [(cc, "c11", "c"), (cxx, "c++20", "cpp")]:
        source = out / f"client.{ext}"
        source.write_text(f"""#include "graphc.h"
#include <math.h>
#include <string.h>

int main(int argc, char **argv) {{
  {by_id[ids["rows"]]["c_result"]} v;
  memset(&v, 0, sizeof(v));
  v.length = 1;
  v.items[0].ok = true;
  v.items[0].value.f_label.length = 2;
  v.items[0].value.f_label.items[1] = 0x1f343;
  v.items[0].value.f_slope = -1.5f;
  v.items[0].value.f_value = UINT64_MAX;
  // Garbage in inactive fields and tails must never reach the graph.
  v.items[0].value.f_label.items[2] = 0xd800;
  v.items[0].error.length = UINT64_MAX;
  v.items[1].error.length = UINT64_MAX;
  if (argc > 1) {{
    switch (argv[1][0]) {{
      case 'v': v.length = UINT64_MAX; break;
      case 's': v.items[0].value.f_label.length = 6; break;
      case 'u': v.items[0].value.f_label.items[0] = 0xdfff; break;
      case 'x': v.items[0].value.f_label.items[0] = 0x110000; break;
      case 'f': v.items[0].value.f_slope = INFINITY; break;
      case 'd': (void){names["f64"]}(NAN); break;
    }}
  }}
  v = {names["rows"]}(v);
  if (v.length != 1 || !v.items[0].ok || v.items[0].error.length ||
      v.items[1].error.length || v.items[0].value.f_label.length != 2 ||
      v.items[0].value.f_label.items[1] != 0x1f343 ||
      v.items[0].value.f_label.items[2] || v.items[0].value.f_slope != -1.5f ||
      v.items[0].value.f_value != UINT64_MAX) return 4;
  if ({names["u64"]}(UINT64_MAX) != UINT64_MAX ||
      {names["i8"]}(INT8_MIN) != INT8_MIN || {names["u32"]}(UINT32_MAX) != UINT32_MAX ||
      {names["f64"]}(-0.25) != -0.25 || {names["square"]}(1.5f) != 2.25f ||
      signbit({names["f32"]}(-0.0f)) || signbit({names["f64"]}(-0.0))) return 5;
  return 0;
}}
""")
        app = root / f"host-{ext}"
        objects = [out / u["file"] for u in units]
        subprocess.run(
            [compiler, "-std=" + standard, *warnings, source, guards, *objects, "-o", app],
            check=True,
            timeout=60,
        )
        native(app)
        for option, reason in zip(
            "vsuxfd",
            ["capacity", "capacity", "unicode", "unicode", "numeric", "numeric"],
            strict=True,
        ):
            assert json.loads(native(app, option, status=2)) == {
                "error": reason,
                "node": ids["f64" if option == "d" else "rows"],
                "site": 0,
            }


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "host.sqlite"
    ids = seed(db)
    commands(root, db, ids)
    embedding(root, db, ids)
