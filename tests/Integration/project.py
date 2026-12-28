"""Launch from a working directory like an MCP client with a single registration."""

import argparse
import concurrent.futures
import json
import os
import shutil
import sqlite3
import subprocess
import tempfile
from pathlib import Path

from standard_library import ORIGINAL


def run(cwd, binary, *args, data="", fails=None):
    command = [binary, *args]
    proc = subprocess.run(
        command, cwd=cwd, input=data, text=True, capture_output=True, timeout=180, check=False
    )
    if fails:
        assert proc.returncode == 1 and fails in proc.stderr, proc
        assert proc.stdout == "", proc
        return None
    assert proc.returncode == 0, proc
    return proc.stdout


def project(cwd, *args, fails=None):
    output = run(cwd, mcp, *args, "--show-project", fails=fails)
    return json.loads(output) if output else None


def talk(cwd, *calls, flags=()):
    batch = [
        ("initialize", {"protocolVersion": "2025-11-25"}),
        ("tools/list", {}),
        *(("tools/call", {"name": name, "arguments": args}) for name, args in calls),
    ]
    frames = "".join(
        json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": params}) + "\n"
        for i, (method, params) in enumerate(batch)
    )
    lines = run(cwd, mcp, *flags, data=frames).splitlines()
    assert len(lines) == len(batch), lines
    replies = [json.loads(line) for line in lines]
    assert [r["id"] for r in replies] == list(range(len(batch)))
    assert replies[0]["result"]["serverInfo"]["name"] == "graph-mcp"
    assert replies[1]["result"]["tools"]
    return [r["result"]["structuredContent"] for r in replies[2:]]


def simultaneous(base):
    root = base / "parallel"
    root.mkdir()
    (root / ".git").mkdir()

    def launch(_):
        reply = talk(root, ("graph.packages", {}))[0]
        assert "snapshot" in reply, reply
        return reply["snapshot"]

    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        assert len(set(pool.map(launch, range(16)))) == 1
    assert (root / ".graphc" / ".gitignore").exists()


def discovery(base):
    root = base / "workspace"
    root.mkdir()
    (root / ".git").write_text("gitdir: ../worktrees/project")
    inner = root / "inside" / "two words"
    inner.mkdir(parents=True)
    metadata = root / ".graphc"
    db = metadata / "graph.sqlite"
    # Common filenames alone do not turn an unrelated project into a GraphC project.
    (inner / "packages.json").write_text('{"a":"b"}')
    (inner / "sources.json").write_text("not a manifest")
    with sqlite3.connect(inner / "application.db") as connection:
        connection.execute("CREATE TABLE user_data (value TEXT)")
    original = (inner / "application.db").read_bytes()
    assert project(inner) == {
        "root": str(root),
        "database": str(db),
        "packages": None,
        "existing": False,
        "discovered": True,
    }
    assert project(inner, "--project", ".")["root"] == str(inner)
    talk(inner)
    run(inner, mcp, "--db", fails="unknown or incomplete")
    run(inner, mcp, "--project", root, "--db", db, fails="select --db or --project")
    run(inner, mcp, "--jobs", "0", fails="1..16")
    assert not metadata.exists()
    assert not talk(inner, ("graph.packages", {}), flags=("--tools", "graph.packages"))[0][
        "installed"
    ]
    assert project(inner)["existing"]
    assert (inner / "application.db").read_bytes() == original
    # Prefer the conventional store. Never choose between peers by directory order.
    custom = root / "my-project.sqlite3"
    shutil.copyfile(db, custom)
    assert project(inner)["database"] == str(db)
    elsewhere = base / "legacy"
    elsewhere.mkdir()
    (elsewhere / "src").mkdir()
    first = elsewhere / "one.sqlite"
    second = elsewhere / "two.db"
    shutil.copyfile(db, first)
    assert project(elsewhere / "src")["database"] == str(first)
    shutil.copyfile(db, second)
    project(elsewhere, fails="multiple GraphC stores")
    assert not project(elsewhere, "--db", second)["discovered"]
    assert not project(elsewhere, first)["discovered"]
    # A nested repository is a boundary even if the outer directory is ambiguous.
    (elsewhere / "src" / ".git").mkdir()
    assert project(elsewhere / "src")["root"] == str(elsewhere / "src")
    assert not (elsewhere / "src" / ".graphc").exists()
    assert not (inner / ".graphc").exists()
    return root, inner


def initialize(directory):
    # Keep parallel review, including on single-CPU sanitizer builders.
    return json.loads(run(directory, cli, "init", "--jobs", "2"))


def bootstrap(base, root, inner):
    first = initialize(inner)
    assert first["ok"] and not first["unchanged"] and first["catalog_built"]
    assert first["installed"] == 11 and first["releases"] >= 44
    assert first["verification"]["ok"] and first["verification"]["policy"] == "tested"
    assert first["verification"]["stats"]["test_executions"] > 0
    assert first["verification"]["stats"]["external_calls"] == 0
    meta = root / ".graphc"
    config = meta / "sources.json"
    assert json.loads(config.read_text())["sources"][0]["directory"] == "catalog"
    lock = meta / "graphc.lock"
    pins = lock.read_bytes()
    versions = {name: pin["manifest"]["version"] for name, pin in json.loads(pins)["packages"].items()}
    assert versions.pop("std.http") == "3.1.0"
    assert versions.pop("std.encoding") == "3.1.0"
    assert set(versions.values()) == {"3.0.0"}
    assert (meta / ".gitignore").read_text().splitlines() == [
        "/graph.sqlite*",
        "/catalog/",
        "/sources.json",
    ]
    second = json.loads(run(base, cli, "init", root))
    assert second["unchanged"] and not second["catalog_built"] and "verification" not in second
    assert second["commit"] == first["commit"] and second["lock_digest"] == first["lock_digest"]
    assert lock.read_bytes() == pins
    query = {
        "params": ["i32", "i32"],
        "output": "i32",
        "effects": [],
        "ensures": ["le", ["result"], ["arg", 0]],
        "evidence": ["formal_proof"],
    }
    installed, available, found, refusal = talk(
        inner,
        ("graph.packages", {}),
        ("graph.package_catalog", {}),
        ("stdlib.find", {"request": query}),
        ("graph.package_install", {"lock": json.loads(pins)}),
    )
    assert installed["total"] == 11 and installed["lock_digest"] == first["lock_digest"]
    assert available["total"] == first["releases"]
    assert "math.min" in [item["key"] for item in found["items"]]
    assert refusal["error"] == "protected"
    # The lock alone can restore a clean checkout, including a different absolute path.
    clone = base / "another project"
    (clone / ".graphc").mkdir(parents=True)
    copy = clone / ".graphc" / lock.name
    copy.write_bytes(pins)
    restored = initialize(clone)
    assert restored["lock_digest"] == installed["lock_digest"]
    assert restored["verification"]["snapshot"] == first["verification"]["snapshot"]
    assert copy.read_bytes() == pins
    assert talk(base, ("graph.packages", {}), flags=("--project", clone))[0] == installed
    # Resolve the prior default line out of the new catalog, then restore it
    # with init. Its original index cannot include any newer 3.x releases.
    historical = base / "last version two"
    previous_meta = historical / ".graphc"
    previous_meta.mkdir(parents=True)
    manifest = historical / "legacy.json"
    application = json.loads(pins)["root"]
    application["dependencies"] = dict.fromkeys(application["dependencies"], "^2.0.0")
    manifest.write_text(json.dumps(application))
    previous_lock = previous_meta / lock.name
    run(root, cli, "package", "resolve", "--manifest", manifest, "--packages", config,
        "--out", previous_lock)
    version_two = initialize(historical)
    assert version_two["installed"] == 11 and version_two["releases"] == 33
    old = json.loads(previous_lock.read_text())
    assert version_two["lock_digest"] != first["lock_digest"]
    # A previous eight-package bootstrap lock must still reproduce its
    # original catalog. Reinitialization never silently adds service packages.
    legacy = base / "previous bootstrap"
    (legacy / ".graphc").mkdir(parents=True)
    # Recreate the pre-2.4 lock including the weaker testing dependency.
    # This keeps the historical 24-release catalog and its lock digest fixed.
    for name, version in (("std.collections", "2.3.0"), ("std.math", "2.3.0"),
                          ("std.testing", "2.0.0"), ("std.time", "2.0.0")):
        previous = old["packages"][name]
        assert previous["manifest"]["version"] == "2.4.0"
        previous["manifest"]["version"] = version
        previous["digest"] = ORIGINAL[f"{name}@{version}"]
    old["packages"]["std.testing"]["manifest"]["dependencies"]["std.collections"] = "^2.0.0"
    encoding = old["packages"]["std.encoding"]
    assert encoding["manifest"]["version"] == "2.2.0"
    encoding["manifest"]["version"] = "2.1.0"
    encoding["digest"] = "b2d47a1e4e2381970e720ecc8ae805ed6d0be20ac0eb68158587c2df91d90d18"
    # A previous release of an existing package must keep its catalog index
    # too, even after deleting the catalog and rebuilding from the same lock.
    resource = old["packages"]["std.resource"]
    assert resource["manifest"]["version"] == "2.1.0"
    resource["manifest"]["version"] = "2.0.0"
    resource["digest"] = "ef139bbc3cd2af652645949e7fb55d75a9c3a311da72dce530680fe1bfc39b41"
    owned = base / "resource bootstrap"
    metadata = owned / ".graphc"
    metadata.mkdir(parents=True)
    (metadata / lock.name).write_text(json.dumps(old))
    restored = initialize(owned)
    assert restored["installed"] == 11 and restored["releases"] == 27
    previous_index = (metadata / config.name).read_bytes()
    shutil.rmtree(metadata / "catalog")
    repair = initialize(owned)
    assert repair["unchanged"] and repair["catalog_built"]
    assert repair["lock_digest"] == restored["lock_digest"]
    assert (metadata / config.name).read_bytes() == previous_index
    del old["root"]["dependencies"]["std.resource"]
    del old["packages"]["std.resource"]
    previous = base / "before resource library"
    (previous / ".graphc").mkdir(parents=True)
    (previous / ".graphc" / lock.name).write_text(json.dumps(old))
    restored = initialize(previous)
    assert restored["installed"] == 10 and restored["releases"] == 26
    for package in ("std.net", "std.http"):
        del old["root"]["dependencies"][package]
        del old["packages"][package]
    original = legacy / ".graphc" / lock.name
    original.write_text(json.dumps(old))
    restored = initialize(legacy)
    assert restored["installed"] == 8 and restored["releases"] == 24
    assert (
        restored["lock_digest"]
        == "b51d8428e91d27573dd3b6341f63aca456e109c63046a8807edb2756e0c8674d"
    )
    assert json.loads(run(legacy, cli, "init"))["unchanged"]
    assert json.loads(original.read_text()) == old
    upgrade_bootstrap(legacy, previous_meta / config.name, previous_lock, restored, version_two)
    corrupt = json.loads(pins)
    corrupt["root"]["name"] = "different.app"
    copy.write_text(json.dumps(corrupt))
    run(clone, cli, "init", fails="lockfile")
    assert json.loads(copy.read_text()) == corrupt
    assert talk(clone, ("graph.packages", {}))[0] == installed
    return config


def upgrade_bootstrap(root, config, lock, existing, current):
    """Upgrade an eight-package project only after an explicit review."""
    meta = root / ".graphc"
    args = [
        "package",
        "update",
        meta / "graph.sqlite",
        "--packages",
        config,
        "--locked",
        lock,
        "--allow-spec-changes",
        "--policy",
        "tested",
    ]
    review = json.loads(run(root, cli, *args, "--preview"))
    assert review["ok"] and not review["staged"]
    proof = review["compatibility"]
    durations = {"std.time." + name for name in ("microseconds", "milliseconds", "seconds")}
    assert proof["checked"] == proof["affected"] == len(durations)
    assert {row["export"] for row in proof["comparisons"] if row["status"] == "proven"} == durations
    assert {row["export"] for row in proof["added_guarantees"]} == durations | {
        "std.collections.index_of", "std.collections.is_sorted", "std.math.max_of", "std.math.min_of"
    }
    assert review["changes"] == [
        {"from": "2.3.0", "name": "std.collections", "to": "2.4.0"},
        {"from": "2.1.0", "name": "std.encoding", "to": "2.2.0"},
        {"from": None, "name": "std.http", "to": "2.0.0"},
        {"from": "2.3.0", "name": "std.math", "to": "2.4.0"},
        {"from": None, "name": "std.net", "to": "2.0.0"},
        {"from": None, "name": "std.resource", "to": "2.1.0"},
        {"from": "2.0.0", "name": "std.testing", "to": "2.4.0"},
        {"from": "2.0.0", "name": "std.time", "to": "2.4.0"},
    ]
    for metric in ("compilation_executions", "test_executions"):
        before, after = [item["verification"]["stats"][metric] for item in (existing, current)]
        # Each changed conversion supersedes one compiled body and one existing test.
        expected = after - before + len(durations)
        assert review["verification"]["stats"][metric] == expected > 0, metric
    assert json.loads(run(root, cli, "init"))["lock_digest"] == existing["lock_digest"]
    applied = json.loads(run(root, cli, *args, "--if-review", review["review"]))
    assert applied["ok"] and applied["lock_digest"] == current["lock_digest"]
    assert not applied["verification"]["stats"]["test_executions"]
    shutil.copytree(config.parent / "catalog", meta / "catalog", dirs_exist_ok=True)
    shutil.copyfile(config, meta / config.name)
    shutil.copyfile(lock, meta / lock.name)
    restored = initialize(root)
    assert restored["unchanged"] and restored["installed"] == 11 and not restored["catalog_built"]


def overrides(base, config):
    other = base / "own"
    other.mkdir()
    explicit = other / "explicit.db"
    data = json.loads(config.read_text())
    data["sources"][0]["directory"] = str(config.parent / "catalog")
    source = other / "graphc.sources.json"
    source.write_text(json.dumps(data))
    project(other, fails="external catalog")
    assert not (other / ".graphc").exists()
    assert project(other, "--db", explicit)["packages"] is None
    assert not explicit.exists()
    assert (
        talk(other, ("graph.package_catalog", {}), flags=("--db", explicit))[0]["error"]
        == "package_source"
    )
    assert (
        talk(other, ("graph.package_catalog", {}), flags=("--packages", source))[0]["total"] >= 26
    )
    assert project(other, explicit, "--packages", source)["packages"] == str(source)
    source.write_text("invalid")
    run(other, mcp, fails="at byte")
    assert project(other, "--packages", config)["packages"] == str(config)
    source.unlink()
    # Legacy discovery works for a recognized document inside this project.
    local = other / "catalog"
    shutil.copytree(config.parent / "catalog", local)
    common = other / "packages.json"
    shutil.copyfile(config, common)
    assert project(other)["packages"] == str(common)
    shutil.copyfile(config, source)
    project(other, fails="multiple source")
    run(other, cli, "init", fails="multiple source")
    assert project(other, "--packages", source)["packages"] == str(source)


def refuse_unsafe(base, config):
    target = base / "unsafe"
    target.mkdir()
    directory = target / ".graphc"
    directory.symlink_to(config.parent, target_is_directory=True)
    project(target, fails="local project directory")
    run(target, cli, "init", fails="local project directory")
    directory.unlink()
    directory.mkdir()
    db = directory / "graph.sqlite"
    for path in (db, Path(str(db) + "-wal")):
        path.symlink_to(config.parent / "graph.sqlite")
        project(target, fails="without links")
        path.unlink()
    db.write_bytes(b"ordinary application data")
    project(target, fails="expected a GraphC database")
    assert db.read_bytes() == b"ordinary application data"
    db.unlink()
    os.link(config.parent / "graph.sqlite", db)
    project(target, fails="without links")
    db.unlink()
    # Refuse to import dependencies over pre-existing graph work.
    run(target, cli, "demo", db)
    run(target, cli, "init", fails="not empty")
    assert not (directory / "catalog").exists()
    assert not talk(target, ("graph.packages", {}))[0]["installed"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    directory = parser.parse_args().bin.resolve()
    mcp, cli = directory / "graph-mcp", directory / "graphc"
    with tempfile.TemporaryDirectory() as work:
        base = Path(work).resolve()
        simultaneous(base)
        root, inner = discovery(base)
        config = bootstrap(base, root, inner)
        overrides(base, config)
        refuse_unsafe(base, config)
    print(
        "Working-directory discovery, local verification, portable locks and explicit overrides passed."
    )
