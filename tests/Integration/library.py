"""Static library packages, cross-target determinism and real C/C++ linking."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, examples, cc, cxx = map(Path, sys.argv[1:])


def run(*words, payload=None, status=0):
    p = subprocess.run(
        [cli, *words],
        check=False,
        text=True,
        input=json.dumps(payload) if payload else "",
        capture_output=True,
        timeout=90,
    )
    assert p.returncode == status, (words, p.stdout[:500], p.stderr[:500])
    assert not (p.stdout if status == 1 else p.stderr)
    return json.loads(p.stderr if status == 1 else p.stdout)


def files(directory):
    return {p.name: p.read_bytes() for p in directory.iterdir()}


def build_client(directory, compiler, standard, *inputs):
    result = directory / "program"
    subprocess.run(
        [
            compiler,
            f"-std={standard}",
            "-Wall",
            "-Wextra",
            "-Werror",
            *inputs,
            "libgraphc.a",
            "-o",
            "program",
        ],
        cwd=directory,
        check=True,
        timeout=60,
    )
    return result


def compare_packages(root, db, info):
    for triple in info["targets"]:
        opts = ["--target", triple, "-O2"]
        objects = root / ("objects-" + triple)
        directory = root / ("pkg-" + triple)
        fresh = root / ("fresh-" + triple)
        canonical = run("build", db, *opts, "--out", objects)
        built = run("build", db, *opts, "--jobs", "2", "--library", directory)
        assert built["archive_executions"] == 1 and built["materialized"]
        assert built["stats"]["query_executions"] == 0
        assert built["artifact"] == canonical["artifact"]
        original = files(objects)
        package = files(directory)
        assert set(package) == {"graphc.h", "graphc_guards.c", "manifest.jsonl", "libgraphc.a"}
        for path in ["graphc.h", "graphc_guards.c"]:
            assert original[path] == package[path]
        old, *old_rows = map(json.loads, original["manifest.jsonl"].splitlines())
        header, *rows = map(json.loads, package["manifest.jsonl"].splitlines())
        assert header.pop("kind") == "graphc-static-library"
        assert old.pop("kind") == "graphc-object-set"
        assert header.pop("archive") == "libgraphc.a"
        assert header.pop("archive_digest") == built["archive_digest"]
        assert header.pop("archive_bytes") == built["archive_bytes"] == len(package["libgraphc.a"])
        assert header == old
        for row in rows:
            row["file"] = row.pop("member")
        assert rows == old_rows
        rebuilt = run("build", db, *opts, "--no-cache", "--library", fresh)
        assert rebuilt["archive_digest"] == built["archive_digest"]
        assert rebuilt["stats"]["compilation_executions"] == 2 and files(fresh) == package
        repeated = root / ("repeat-" + triple)
        warm = run("build", db, *opts, "--library", repeated)
        assert warm["archive_executions"] == 0 and warm["archive_reused"] == 1, warm
        assert warm["archive_digest"] == built["archive_digest"] and files(repeated) == package
        assert run("build", db, *opts, "--library", directory, status=1)["error"] == "file"
        assert files(directory) == package
        if triple != info["target"]:
            blocked = root / "blocked"
            result = run("build", db, *opts, "--policy", "release", "--library", blocked, status=2)
            assert not result["ok"] and not blocked.exists()


def client_test(root, db, inc, policy):
    path = root / "reviewed library"
    result = run("build", db, *policy, "--entry", "twice", "--library", path)
    assert result["units"] == 2 and result["stats"]["query_executions"] == 0
    assert result["archive_executions"] == 1 and not result["archive_reused"], result
    (path / "client.c").write_bytes((examples / "twice.c").read_bytes())
    assert native(build_client(path, cc, "c11", "client.c", "graphc_guards.c")) == "42"
    scoped = root / "inc"
    part = run("build", db, *policy, "--root", inc, "--library", scoped)
    assert part["entry"] == inc and part["units"] == 1
    assert part["archive_digest"] != result["archive_digest"]
    assert part["public_interface"] == result["public_interface"]
    unreviewed = run("build", db, "-O2", "--entry", "twice", "--library", root / "unreviewed-library")
    assert unreviewed["archive_executions"] == 0 and unreviewed["archive_reused"] == 1, unreviewed
    assert unreviewed["archive_digest"] == result["archive_digest"]
    source = (scoped / "graphc.h").read_text()
    assert "graphc_export_inc" in source and "graphc_export_twice" not in source


def guard_test(root):
    db = root / "guard.sqlite"
    program = json.loads((examples / "release.json").read_text())
    program["changes"] = program["changes"][:1]
    fn = program["changes"][0]["args"]
    fn["payload"]["body"] = ["div", 84, ["arg", 0]]
    run("apply", db, payload=program)
    for custom in [False, True]:
        directory = root / ("cpp" if custom else "c")
        run("build", db, "--library", directory)
        _, row = map(json.loads, (directory / "manifest.jsonl").read_text().splitlines())
        name = row["c_function"]
        source = (
            f'#include "graphc.h"\nint main(void) {{ return {name}(2) != 42 || {name}(0) != 0; }}\n'
        )
        if custom:
            (directory / "host.cpp").write_text(
                source + "#include <cstdlib>\n"
                "void graphc_fail(int64_t code, uint64_t, uint64_t, uint64_t site) {\n"
                "  std::_Exit(code == 1 && site == 1 ? 17 : 1);\n}\n"
            )
            native(build_client(directory, cxx, "c++20", "host.cpp"), status=17)
        else:
            (directory / "host.c").write_text(source)
            app = build_client(directory, cc, "c11", "host.c", "graphc_guards.c")
            failure = json.loads(native(app, status=2))
            assert failure == {"error": "division", "node": fn["id"], "site": 1}


def ios_client_test(root):
    """Link both iOS packages when Xcode has the SDK. Running them needs a simulator."""
    linked = []
    for sdk, triple in [
        ("iphoneos", "arm64-apple-ios17.0.0"),
        ("iphonesimulator", "arm64-apple-ios17.0.0-simulator"),
    ]:
        found = subprocess.run(["xcrun", "--sdk", sdk, "--show-sdk-path"], capture_output=True)
        if found.returncode:
            continue
        directory = root / ("pkg-" + triple)
        (directory / "client.c").write_bytes((examples / "twice.c").read_bytes())
        subprocess.run(
            ["xcrun", "--sdk", sdk, "clang", "-target", triple, "-std=c11", "-Wall", "-Wextra",
             "-Werror", "-Wl,-fatal_warnings", "client.c", "graphc_guards.c", "libgraphc.a",
             "-o", "program"],
            cwd=directory,
            check=True,
            timeout=60,
        )
        linked.append(triple)
    return linked


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "lib.sqlite"
    info = run("version")
    assert "--library" in run("build", "--help")["usage"]
    program = json.loads((examples / "release.json").read_text())
    program["changes"] += json.loads((examples / "release-api.json").read_text())["changes"]
    policy = ["--policy-file", examples / "release-policy.json", "-O2"]
    run("apply", db, *policy, "--allow-spec-changes", payload=program)
    bad = root / "invalid"
    for flag in ["--library", "--exe", "--out"]:
        for pair in [[flag, bad, "--library", bad], ["--library", bad, flag, bad]]:
            assert run("build", db, *pair, status=1)["error"] == "usage"
    assert run("run", db, "--library", bad, status=1)["error"] == "usage"
    assert run("build", db, "--library", status=1)["error"] == "usage"
    assert not bad.exists()
    compare_packages(root, db, info)
    client_test(root, db, program["changes"][0]["args"]["id"], policy)
    guard_test(root)
    ios = ios_client_test(root) if sys.platform == "darwin" else []
    print(json.dumps({"ios_linked": ios, "ios_executed": False}))
