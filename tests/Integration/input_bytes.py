"""Real binary input snapshots, deterministic fixture identity and native hosts."""
import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import zlib

from native_program import native

cli, mcp, examples, cc = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client

batch = json.loads((Path(examples) / "adler32.json").read_text())
checksum = batch["changes"][0]["args"]["id"]
size = "32000000-0000-4000-8000-000000000005"
read = "32000000-0000-4000-8000-000000000006"
maximum = 16 * 1024**2
rng = random.Random(7731)


def graph(*args, data=b"", status=0):
    p = subprocess.run([cli, *args], input=data, capture_output=True, timeout=60)
    assert p.returncode == status, (p.returncode, args, p.stdout, p.stderr)
    assert not (p.stdout if status == 1 else p.stderr), p
    return json.loads(p.stderr if status == 1 else p.stdout)


def function(params, body):
    return {"effects": ["input"], "interface": {"params": params, "result": "i64"}, "body": body}


fixtures = [b"", b"\x00", b"a", b"\xff\x00\x80\x7f", b"GraphC\r\n", bytes(range(256)),
            "GraphC 🌏".encode(), *[rng.randbytes(n) for n in (257, 8191, 8192, 8193, 65521, 131072)]]
with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "checksums.sqlite"
    with Client(mcp, db, "--structured-only", "--policy", "tested") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, **batch)
        assert call("commit", tx=tx)["stats"]["test_executions"] == 3
        assert call("execute", id=checksum, args=[], error=True)["error"] == "effects"
        for value in (None, {}, {"hex": "f"}, {"hex": "00", "path": "/tmp"}, {"file": "x"}):
            assert call("execute", id=checksum, args=[], input=value, error=True)["error"] in ("type", "input")
        for data in fixtures:
            reply = call("execute", id=checksum, args=[], input={"hex": data.hex()})
            assert reply["result"] == zlib.adler32(data)
            assert reply["input"]["bytes"] == len(data)
            assert reply["stats"]["compilation_executions"] == 0
            if data.isascii():
                text = call("execute", id=checksum, args=[], input=data.decode())
                assert reply["input"] == text["input"] and reply["result"] == text["result"]
        tx = call("begin")["tx"]
        assert call("add_test", tx=tx, subject=checksum, args=[], expected=1, error=True)["error"] == "effects"
        call("add_test", tx=tx, subject=checksum, args=[], input="GraphC\n", expected=168886848)
        assert call("commit", tx=tx)["stats"]["test_executions"] == 1
    later = graph("verify", db, "--policy", "tested", "--verbose")
    assert later["stats"]["query_executions"] == 0
    assert {e["details"]["input"]["bytes"] for e in later["results"]} == {0, 4, 7, 9}
    for flags in ([], ["-O2"]):
        binary = root / ("adler" + "".join(flags))
        graph("build", db, "--exe", binary, *flags)
        for data in fixtures:
            found = graph("run", db, "--stdin", *flags, data=data)
            assert found["result"] == int(native(binary, data=data)) == zlib.adler32(data)
            assert found["stats"]["compilation_executions"] == 0
        assert json.loads(native(binary, data=b"x" * (maximum + 1), status=1))["error"] == "limit"
    assert graph("run", db, status=1)["error"] == "effects"
    assert graph("run", db, "--stdin", "--stdin", status=1)["error"] == "usage"
    assert graph("build", db, "--stdin", status=1)["error"] == "usage"
    assert graph("run", db, "--stdin", data=b"\x00" * (maximum+1), status=1)["error"] == "limit"

    with Client(mcp, db, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("create", tx=tx, kind="function", name="size", id=size,
             payload=function([], ["input_length"]))
        call("create", tx=tx, kind="function", name="byte_at", id=read,
             payload=function(["i64"], ["byte", ["arg", 0]]))
        assert call("execute", tx=tx, id=read, inputs=[[0], [1]], input={"hex": "00ff"})["results"] == [0, 255]
        error = call("execute", tx=tx, id=read, inputs=[[0], [2]], input="hi", error=True)
        assert error["error"] == "bounds" and error["case"] == 1 and error["node"] == read
        assert call("commit", tx=tx)["ok"]

    binary = root / "size"
    graph("build", db, "--entry", "size", "--exe", binary)
    assert native(binary, data=b"x" * maximum) == str(maximum)
    assert graph("run", db, "--stdin", "--entry", "size", "--timeout-ms", "20000",
                 data=b"x" * maximum)["result"] == maximum
    binary = root / "byte_at"
    graph("build", db, "--entry", "byte_at", "--exe", binary)
    assert native(binary, "3", data=b"\x00ABC") == "67"
    for idx, data in [("0", b""), ("-1", b"test"), ("4", b"test")]:
        assert json.loads(native(binary, idx, data=data, status=2)) == {"error": "bounds", "node": read, "site": 1}

    out = root / "export"
    graph("build", db, "--out", out)
    header, *units = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    for unit in units:
        assert unit["entry"].startswith("input_graphc_fn_") and unit["effects"] == ["input"]
        assert unit["c_params"][:2] == ["const uint8_t *", "uint64_t"]
    adapter = out / "main.c"
    adapter.write_text(f'''#include "graphc.h"
#include <stdio.h>
int main(void) {{
  const uint8_t data[] = {{255, 0, 128, 127}};
  if ({units[1]["c_function"]}(NULL, 0) != 0) return 1;
  if ({units[2]["c_function"]}(data, 4, 2) != 128) return 2;
  printf("%lld\\n", (long long){units[0]["c_function"]}(data, 4));
  return 0;
}}
''')
    app = root / "host"
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", adapter,
                    out / header["guards"], *[out / u["file"] for u in units], "-o", app], check=True)
    assert native(app) == "92209663"

    exported = root / "input.gcs"
    target = root / "import.sqlite"
    graph("snapshot", "export", db, exported)
    graph("snapshot", "import", target, exported)
    assert graph("run", target, "--entry", "adler32", "--stdin", data=fixtures[3])["result"] == 92209663
