"""Compile independently linkable programs, exercise their CLI and consume C headers."""
import concurrent.futures
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from native_program import native

cli, examples, cc, cxx = sys.argv[1:]
release = json.loads((Path(examples) / "release.json").read_text())
increment, twice = [change["args"]["id"] for change in release["changes"][:2]]
minimum, maximum = -(2**63), 2**63 - 1


def graph(*args, payload=None, status=0, env=None):
    raw = json.dumps(payload) if payload else ""
    r = subprocess.run([cli, *args], input=raw, text=True, capture_output=True, env=env, timeout=60)
    assert r.returncode == status, (r.returncode, r.args, r.stdout, r.stderr)
    assert not (r.stdout if status == 1 else r.stderr), r
    return json.loads(r.stderr if status == 1 else r.stdout)


def function(n, name, params, result, body):
    return {"op": "graph.create", "args": {"id": f"21000000-0000-4000-8000-{n:012d}",
            "kind": "function", "name": name, "payload": {"effects": [], "body": body,
            "interface": {"params": params, "result": result}}}}


with tempfile.TemporaryDirectory() as work:
    root = Path(work) / "Graph C's (native) $tests"
    root.mkdir()
    cache_home = root / "trusted cache"
    os.environ["XDG_CACHE_HOME"] = str(cache_home)
    db = root / "example.sqlite"
    program = root / "twice; touch should_never_exist"
    release_report = graph("apply", db, "--policy", "release", payload=release)
    assert graph("run", db, "--", status=1)["error"] == "missing_entry"
    assert graph("run", db, "--entry", "absent", status=1)["error"] == "missing_entry"
    assert graph("run", db, "--entry", "twice", "--", "40")["result"] == 42
    assert graph("run", db, "--root", twice, "--", "-42")["result"] == -40
    assert graph("run", db, "--entry", "twice", "--", "true", status=1)["error"] == "type"
    assert graph("run", db, "--entry", "twice", status=1)["error"] == "arity"
    assert graph("build", db, "--exe", program, status=1)["error"] == "missing_entry"
    for extra in [["--out", root / "out", "--exe", program],
                  ["--entry", "twice", "--root", increment], ["--entry", ""],
                  ["--exe", program, "--exe", root / "other"]]:
        assert graph("build", db, *extra, status=1)["error"] == "usage"
    for flag in ["--exe", "--out"]:
        assert graph("run", db, flag, program, status=1)["error"] == "usage"

    # No compiler flags, environment, paths or source come from the graph.
    # A hostile cc on PATH and bogus include flags should have no effect.
    fake = root / "cc"
    fake.write_text("#!/bin/sh\nexit 111\n")
    fake.chmod(0o700)
    env = dict(os.environ, PATH=str(root) + os.pathsep + os.environ["PATH"],
               CFLAGS="-invalid", CPATH=str(root))
    (root / "stdint.h").write_text("#error ambient header\n")
    linked = graph("build", db, "--entry", "twice", "--exe", program, "--policy", "release", env=env)
    assert linked["entry"] == twice and linked["verified_policy"] == "release"
    assert linked["link_executions"] == 1 and linked["stats"]["query_executions"] == 0
    assert linked["bytes"] == program.stat().st_size and os.access(program, os.X_OK)
    if sys.platform == "darwin":
        assert linked["target"].endswith("-apple-macosx14.0.0"), linked
        image = subprocess.check_output(["otool", "-l", program], text=True)
        assert "minos 14.0" in image, image
        libs = subprocess.check_output(["otool", "-L", program], text=True)
    else:
        libs = subprocess.check_output(["readelf", "-d", program], text=True)
    for lib in ("libgraphc", "libLLVM", "libMLIR", "libsqlite", "libz3"):
        assert lib not in libs, libs
    assert native(program, 40) == "42"
    assert native(program, maximum) == str(minimum + 1)
    assert native(program, minimum) == str(minimum + 2)
    assert json.loads(native(program, status=1)) == {"error": "arity", "expected": 1}
    for invalid in [maximum + 1, minimum - 1, "", "1.0", "12x", "+1", "01", " 12", "true"]:
        assert json.loads(native(program, invalid, status=1)) == {
            "error": "argument", "index": 0, "expected": "i64"}
    assert graph("build", db, "--root", twice, "--exe", program, status=1)["error"] == "file"
    duplicate = root / "same"
    other = graph("build", db, "--root", twice, "--exe", duplicate, "--no-cache")
    assert linked["artifact"] == other["artifact"]
    assert other["stats"]["compilation_executions"] == 2
    assert other["executable"] == linked["executable"]
    assert program.read_bytes() == duplicate.read_bytes()

    def export(name, *args):
        target = root / name
        report = graph("build", db, "--entry", "twice", *args, "--exe", target)
        return report, target

    warm, another = export("warm", "--policy", "release", "-O2")
    assert warm["link_executions"] == 1, warm  # Optimized profile has its own entry.
    hit, copied = export("cached copy", "--policy", "release", "-O2")
    if (hit["native_cache_hit"] or os.environ.get("GRAPHC_EXPECT_LINUX_NATIVE_CACHE") == "1"
            or (sys.platform == "darwin" and Path("/var/db/xcode_select_link").exists()
                and not Path("/usr/local/lib").exists())):
        assert hit["link_executions"] == hit["host_compile_executions"] == 0, hit
        assert hit["native_cache_hit"] and hit["stats"]["compilation_executions"] == 0
        assert copied.read_bytes() == another.read_bytes() and native(copied, 40) == "42"
        copied.write_bytes(b"corrupt exported file")
        unchanged, clean = export("after output tampering", "--policy", "release", "-O2")
        assert unchanged["native_cache_hit"] and clean.read_bytes() == another.read_bytes()
        rejected, _ = export("other policy", "--policy", "default", "-O2")
        assert not rejected["native_cache_hit"] and rejected["link_executions"] == 1
        larger, _ = export("other memory", "--policy", "release", "-O2", "--memory-bytes", "33554433")
        assert not larger["native_cache_hit"] and larger["link_executions"] == 1

        programs = list((cache_home / "graphc-native-v1").glob("*/program-*"))
        assert programs
        for record in programs:
            record.chmod(0o600)
            record.write_bytes(b"corrupt cache entry")
            record.chmod(0o400)
        repaired, rebuilt = export("after cache corruption", "--policy", "release", "-O2")
        assert repaired["link_executions"] == 1 and not repaired["native_cache_hit"]
        assert rebuilt.read_bytes() == another.read_bytes()
        again, _ = export("after repair", "--policy", "release", "-O2")
        assert again["native_cache_hit"]

        separate = root / "edit.sqlite"
        helper = function(52, "helper", ["i64"], "i64", ["add", ["arg", 0], 1])
        seed = function(51, "main", ["i64"], "i64", ["call", helper["args"]["id"], ["arg", 0]])
        graph("apply", separate, payload={"changes": [seed, helper]})
        first = root / "before edit"
        graph("build", separate, "--entry", "main", "--exe", first)
        mutation = {"op": "graph.mutate", "args": {"id": helper["args"]["id"],
                    "body": ["add", ["arg", 0], 2]}}
        graph("apply", separate, payload={"changes": [mutation]})
        second = root / "after edit"
        edited = graph("build", separate, "--entry", "main", "--exe", second)
        fresh = root / "after edit fresh"
        full = graph("build", separate, "--entry", "main", "--exe", fresh, "--no-cache")
        assert edited["link_executions"] == 1 and edited["host_compile_executions"] == 0
        assert edited["host_object_cache_hit"] and not edited["native_cache_hit"]
        assert full["link_executions"] == full["host_compile_executions"] == 1
        assert native(first, 40) == "41" and native(second, 40) == "42"
        assert second.read_bytes() == fresh.read_bytes()

        leaf = function(53, "leaf", ["i64"], "i64", ["add", ["arg", 0], 3])
        redirect = {"op": "graph.mutate", "args": {"id": helper["args"]["id"],
                    "body": ["call", leaf["args"]["id"], ["arg", 0]]}}
        graph("apply", separate, payload={"changes": [leaf, redirect]})
        redirected = root / "redirected dependency"
        dependency = graph("build", separate, "--entry", "main", "--exe", redirected)
        assert dependency["host_object_cache_hit"] and not dependency["native_cache_hit"]
        reference = root / "fresh dependency"
        graph("build", separate, "--entry", "main", "--exe", reference, "--no-cache")
        assert native(redirected, 40) == "43" and redirected.read_bytes() == reference.read_bytes()

        def cache_reader(number):
            return export(f"concurrent hit {number}", "--policy", "release", "-O2")

        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            for report, output in pool.map(cache_reader, range(2)):
                assert report["native_cache_hit"] and report["link_executions"] == 0
                assert output.read_bytes() == another.read_bytes()

        # The entry signature is part of the driver, including a same-width
        # type change. Check the new ABI against an independent export.
        signature_db = root / "signature.sqlite"
        signed = function(61, "main", ["i64"], "i64", ["arg", 0])
        graph("apply", signature_db, payload={"changes": [signed]})
        graph("build", signature_db, "--exe", root / "signed")
        change = function(61, "main", ["bool"], "bool", ["arg", 0])
        patch = {"op": "graph.mutate", "args": {"id": signed["args"]["id"],
                "payload": change["args"]["payload"]}}
        graph("apply", signature_db, "--allow-spec-changes", payload={"changes": [patch]})
        boolean = root / "boolean"
        changed_abi = graph("build", signature_db, "--exe", boolean)
        assert not changed_abi["host_object_cache_hit"] and not changed_abi["native_cache_hit"]
        independent = root / "fresh boolean"
        graph("build", signature_db, "--exe", independent, "--no-cache")
        assert boolean.read_bytes() == independent.read_bytes()
        assert native(boolean, "true") == "true"

    target = root / "same destination"
    def race(n):
        return subprocess.run([cli, "build", db, "--root", twice, "--exe", target],
                              capture_output=True, text=True, timeout=45)
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        a, b = list(pool.map(race, range(2)))
        assert sorted([a.returncode, b.returncode]) == [0, 1]
    assert target.read_bytes() == program.read_bytes() and not list(root.glob(".graphc-link-*"))
    link = root / "symlink"
    link.symlink_to(root / "absent")
    assert graph("build", db, "--root", twice, "--exe", link, status=1)["error"] == "file"
    assert not (root / "absent").exists()

    # Build a C and C++ consumer from only the exported directory.
    export = root / "export"
    graph("build", db, "--out", export)
    header, *units = map(json.loads, (export / "manifest.jsonl").read_text().splitlines())
    objects = [export / row["file"] for row in units]
    guards = root / "guards.o"
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-c",
                    export / header["guards"], "-o", guards], check=True)
    for compiler, std, ext in [(cc, "c11", "c"), (cxx, "c++20", "cpp")]:
        adapter = export / f"host.{ext}"
        adapter.write_text(f'''#include "{header["header"]}"
#include <stdio.h>
int main(void) {{
  printf("%lld\\n", (long long){units[1]["c_function"]}(40));
  return 0;
}}
''')
        host = root / f"host-{ext}"
        subprocess.run([compiler, "-std=" + std, "-Wall", "-Wextra", "-Werror", adapter,
                        guards, *objects, "-o", host], check=True)
        assert native(host) == "42"

    # Commit a new version while retaining the historical native and ORC view.
    graph("apply", db, payload={"changes": [{"op": "graph.mutate",
          "args": {"id": twice, "name": "increment"}}]})
    assert graph("run", db, "--entry", "increment", "--", "41", status=1)["error"] == "ambiguous_entry"
    assert graph("run", db, "--entry", "twice", "--snapshot", str(release_report["committed"]),
                 "--", "40")["result"] == 42
    db.rename(root / "moved.sqlite")
    executable = Path(work) / "relocated"
    program.rename(executable)
    assert native(executable, 40) == "42"

    a, b = ["arg", 0], ["arg", 1]
    sample = root / "types.sqlite"
    function_list = [
        function(1, "main", ["bool", "i64"], "bool", ["and", a, ["lt", b, 0]]),
        function(2, "divide", ["i64", "i64"], "i64", ["div", a, b]),
        function(3, "positive", ["i64"], "i64", ["assert", ["gt", a, 0], a]),
        function(4, "answer", [], "i64", 42),
        function(5, "tail", ["i64"] * 8, "i64", ["arg", 7]),
        function(6, "recursive", [], "i64", ["call", "21000000-0000-4000-8000-000000000006"]),
        function(7, "limit", ["i64"], "i64", ["fold", 10, a, 0,
                 ["add", ["local", 0], ["local", 1]]]),
    ]
    graph("apply", sample, payload={"changes": function_list})
    rejected = graph("build", sample, "--policy", "critical", "--exe", root / "bad", status=2)
    assert not rejected["ok"] and not (root / "bad").exists()
    assert graph("run", sample, "--", "true", "-1")["result"] is True
    program = root / "main"
    graph("build", sample, "--exe", program, "-O2")
    assert native(program, "true", -1) == "true"
    assert native(program, "false", -42) == "false"
    assert json.loads(native(program, 0, -42, status=1))["expected"] == "bool"
    for i, fn in enumerate(function_list[1:], 2):
        name = fn["args"]["name"]
        exe = root / name
        graph("build", sample, "--entry", name, "--exe", exe, "-O2")
        if name == "answer":
            assert native(exe) == "42"
        elif name == "tail":
            assert native(exe, *range(8)) == "7"
        else:
            inputs, error = {"divide": ([minimum, -1], "division"),
                             "positive": ([0], "assertion"),
                             "recursive": ([], "depth"), "limit": ([11], "bounds")}[name]
            failure = json.loads(native(exe, *inputs, status=2))
            site = 0 if error == "depth" else 1
            assert failure == {"error": error, "node": fn["args"]["id"], "site": site}, failure
            orc = graph("run", sample, "--entry", name, "--", *map(str, inputs), status=1)
            assert orc["node"] == failure["node"] and orc["error"] == error, orc
            assert orc["site"] == site
            if site:
                assert orc["location"]["path"] == ""
            else:
                assert "location" not in orc

    graph_data = json.loads((Path(examples) / "popcount.json").read_text())
    popdb = root / "popcount.sqlite"
    observed = graph("apply", popdb, "--policy", "critical", payload=graph_data)
    assert observed["stats"]["test_cases"] == 258 and observed["stats"]["solver_checks"] == 1
    inputs = [minimum, maximum, 0, 1, -1, 123456789, -123456789]
    for level in [[], ["-O2"]]:
        fn = graph_data["changes"][0]["args"]["id"]
        rows = graph("call", popdb, "graph.execute", *level,
                     payload={"id": fn, "inputs": [[value] for value in inputs]})
        executable = root / f"popcount-{len(level)}"
        graph("build", popdb, "--exe", executable, *level)
        expected = [(value % (2**64)).bit_count() for value in inputs]
        assert rows["results"] == expected
        assert [int(native(executable, value)) for value in inputs] == expected
