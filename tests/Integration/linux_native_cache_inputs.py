#!/usr/bin/env python3
"""Exercise native export invalidation inside a disposable Linux container."""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("graphc", type=Path)
parser.add_argument("--disposable", action="store_true", help="allow changes to the container overlay")
args = parser.parse_args()
if not (args.disposable and sys.platform == "linux" and os.geteuid() == 0
        and Path("/.dockerenv").exists()):
    parser.error("run as root in a disposable Docker overlay with --disposable")
cli = args.graphc.resolve()
entry = "21000000-0000-4000-8000-000000000001"
changes = [
    {"op": "graph.create", "args": {
        "id": entry, "kind": "function", "name": "fixture", "payload": {
            "interface": {"params": ["i64"], "result": "i64"}, "effects": [],
            "body": ["add", ["arg", 0], 2]}}}
]

with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    store = root / "fixture.sqlite"
    env = dict(os.environ, XDG_CACHE_HOME=str(root / "cache"))

    def graph(*args, payload=None):
        run = subprocess.run([cli, *args], input=json.dumps(payload) if payload else None,
                             capture_output=True, text=True, env=env, timeout=120)
        assert run.returncode == 0, (run.args, run.stdout, run.stderr)
        return json.loads(run.stdout)

    def export(name, *args):
        executable = root / name
        result = graph("build", store, "--entry", "fixture", "-O2", "--exe", executable, *args)
        actual = subprocess.check_output([executable, "40"], text=True, timeout=10).strip()
        assert actual == "42", actual
        measures = ("native_cache_hit", "host_object_cache_hit", "host_compile_executions",
                    "link_executions")
        print(json.dumps({"case": name, **{k: result[k] for k in measures}}), flush=True)
        return result, executable.read_bytes()

    def compare(name, miss, *, compiled):
        result, materialized = export(name)
        assert result["native_cache_hit"] is (not miss), result
        assert result["host_compile_executions"] == compiled, result
        assert result["link_executions"] == int(miss), result
        assert materialized == export(f"{name}-fresh", "--no-cache")[1]

    graph("apply", store, payload={"changes": changes})
    compare("initial", True, compiled=1)
    compare("unchanged", False, compiled=0)

    header = Path("/usr/local/include/stdint.h")
    header.parent.mkdir(parents=True, exist_ok=True)
    with header.open("x") as source:
        source.write("#include_next <stdint.h>\ntypedef unsigned gc_round4_fixture_type;\n")
    try:
        compare("header-selection-change", True, compiled=1)
        compare("header-selection-warm", False, compiled=0)
    finally:
        header.unlink()
    compare("header-selection-restored", False, compiled=0)

    os.utime("/usr/bin/cc", None)
    compare("compiler-stamp-change", True, compiled=1)
    compare("compiler-stamp-warm", False, compiled=0)

    libc = Path(subprocess.check_output(["/usr/bin/cc", "-print-file-name=libc.so"],
                                       text=True).strip()).resolve(strict=True)
    content = libc.read_bytes()
    assert b"GNU ld script" in content[:100], libc
    libc.write_bytes(content + b"\n")
    try:
        result, output = export("linked-library-stamp-change")
        assert result["link_executions"] == 1 and not result["native_cache_hit"], result
        assert output == export("linked-library-stamp-change-fresh", "--no-cache")[1]
        compare("linked-library-stamp-warm", False, compiled=0)
    finally:
        libc.write_bytes(content)
