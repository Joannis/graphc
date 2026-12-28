"""Discover commands and reject misplaced flags before opening any output."""
import json
import os
import pty
import subprocess
import sys
import tempfile
from pathlib import Path

cli, mcp, opt = map(Path, sys.argv[1:])
with tempfile.TemporaryDirectory() as work:
    root = Path(work)

    def run(binary, *args, error=False, payload="", code="usage"):
        response = subprocess.run([binary, *args], input=payload, text=True, check=False, cwd=root,
                                  capture_output=True, timeout=30)
        if error:
            assert response.returncode == 1 and not response.stdout, (args, response)
            if binary == cli:
                assert json.loads(response.stderr)["error"] == code, response
            return
        assert response.returncode == 0 and not response.stderr, (args, response)
        return response.stdout if binary == opt else json.loads(response.stdout)

    catalog = run(cli, "--help")
    assert catalog == run(cli, "-h") == run(cli, "help")
    assert set(catalog["commands"]) == {
        "version", "init", "tools", "describe", "demo", "build", "run", "verify", "session", "live", "async", "preview", "apply",
        "call", "snapshot", "cache", "release", "deploy", "smt", "certificate", "package", "stdlib", "add", "install", "test",
        "obligations"}
    for cmd in catalog["commands"]:
        assert run(cli, cmd, "--help")["usage"] == catalog["commands"][cmd]
    version = run(cli, "version")
    assert run(cli, "--version") == version
    assert run(mcp, "--version")["version"] == version["graphc"] == "0.2.0"
    assert version["llvm"] == version["mlir"] == "22.1.8"
    assert version["semantics"] == 21 and version["object_abi"] == 11
    assert version["store_schema"] == 8 and version["worker_protocol"] == 13
    assert version["flow_format"] == "graphc.flow/1"
    assert version["task_format"] == "graphc.tasks/1"
    assert version["async_format"] == "graphc.async/1"
    assert version["release_format"] == "graphc.release/1"
    assert version["fleet_format"] == "graphc.fleet/1"
    assert "graphc.replica/1" in run(cli, "deploy", "--help")["listener"]
    assert version["tensor_format"] == "graphc.tensor/1"
    assert version["application_format"] == "graphc.app/1"
    assert version["application_adapters"] == "graphc.adapters/1"
    assert version["workspace_format"] == "graphc.workspace/1"
    assert version["adapter_format"] == "graphc.adapter/1"
    assert version["buffered_native_abi"] == "graphc.native/2"
    assert version["buffered_replay_format"] == "graphc.replay/2"
    assert version["z3"] and version["libsodium"] and version["sqlite"]
    assert "--structured-only" in run(mcp, "--help")["options"]
    assert any(flag.startswith("--tools ") for flag in run(mcp, "--help")["options"])
    assert "--emit-llvm" in run(opt, "--help")

    for extra in [[], [""], ["search"], ["graph.query,graph.query"], ["graph.search,"],
                  ["graph.fake"], ["graph.query", "--tools", "graph.create"], ["graph.batch"]]:
        run(mcp, "--db", "unopened", "--tools", *extra, error=True)
    assert not (root / "unopened").exists()
    project = run(mcp, "--no-cache", "--show-project")
    assert project["discovered"] and not project["existing"] and project["packages"] is None
    assert Path(project["database"]) == root.resolve() / ".graphc" / "graph.sqlite"
    assert not (root / ".graphc").exists()
    for args in [["--db"], ["--db", "--policy"], ["--db", ""], ["--unknown"]]:
        run(mcp, *args, error=True)
    for jobs in ("0", "17"):
        run(cli, "init", "new", "--jobs", jobs, error=True, code="options")
    for args in [
        ["init", "new", "extra"], ["init", "new", "--packages", "sources.json"],
        ["demo", "--no-cache"], ["demo", "new", "--object", "--no-cache"],
        ["demo", "new", "--object", "a", "--object", "b"],
        ["apply", "--verbose"], ["preview", "--no-cache"], ["preview", "new", "--args", "{}"], ["call", "new", "--no-cache"],
        ["apply", "new", "--args", "{}"], ["call", "new", "graph.history", "--args"],
        ["call", "new", "graph.history", "--args", "{}", "--args", "{}"],
        ["call", "new", "graph.history", "--args", "--no-cache"],
        ["call", "new", "graph.history", "--policy-file", "--args", "{}", "release"],
        ["call", "--no-cache", "graph.search"], ["session", "-O2"],
        ["cache", "keygen", "--all"], ["cache", "keygen", "--help"],
        ["cache", "export", "new", "--no-cache", "--sign", "key"],
        ["cache", "export", "new", "cas", "--sign", "--no-cache"],
        ["certificate","new","--no-cache"], ["smt","new","--no-cache"], ["smt","new","bundle","--policy","release"],
        ["snapshot", "import", "--no-cache", "missing.gcs"],
        ["snapshot", "export", "new", "--no-cache"],
        ["build", "new", "--out", "--no-cache"], ["verify", "--verbose"],
    ]:
        run(cli, *args, error=True)
    assert not list(root.iterdir()), list(root.iterdir())
    # A human (or a process inheriting a terminal) should never need to send
    # an explicit EOF to retrieve the current head.
    history = [cli, "call", ":memory:", "graph.history"]
    master, slave = pty.openpty()
    try:
        terminal = subprocess.run(history, stdin=slave, capture_output=True, timeout=10,
                                  check=True)
        assert json.loads(terminal.stdout) == run(*history)
    finally:
        os.close(slave)
        os.close(master)
    describe = [cli, "call", ":memory:", "graph.describe"]
    arguments = '{\n  "topic": "policy"\n}'
    piped = run(*describe, "--solver-ms", "4321", payload=arguments)
    assert piped["solver_timeout_ms"] == 4321 and piped["solver_resource_limit"] == 5000000
    tuned = run(*describe, "--solver-rlimit", "100000000", payload=arguments)
    assert tuned["solver_resource_limit"] == 100000000
    for value in ["0", "-1", "100000001", "42x"]:
        bad = subprocess.run([*describe, "--solver-rlimit", value], input=arguments, text=True, check=False,
                             capture_output=True, timeout=30)
        assert bad.returncode == 1 and json.loads(bad.stderr)["error"] == "options"
    assert run(*describe, "--args", arguments, "--solver-ms", "4321", payload="bad") == piped
    assert run(*describe, "--solver-ms", "4321", "--args", arguments) == piped
    invalid = subprocess.run([cli, "call", "new", "graph.history", "--args", '{"x":1,"x":1}'],
                             cwd=root, capture_output=True, check=False, timeout=10)
    assert invalid.returncode == 1 and json.loads(invalid.stderr)["error"] == "json"
    assert not list(root.iterdir()), list(root.iterdir())
    # A relative path prefix unambiguously addresses a dash-prefixed filename.
    assert run(cli, "demo", "./-db", "--object", "./-unit.o")["result"] == 42
    assert (root / "-db").is_file() and (root / "-unit.o").is_file()

    # Missing branch names must not silently consume a cache or policy flag,
    # even if a branch has been given that exact name.
    for db in ["./-db", "destination"]:
        run(cli, "call", db, "graph.branch", payload='{"name":"--no-cache"}')
    for args in [["verify", "./-db"], ["build", "./-db"],
                 ["snapshot", "export", "./-db", "wrong.gcs"]]:
        run(cli, *args, "--branch", "--no-cache", error=True)
    assert not (root / "wrong.gcs").exists()
    view = "--branch=--no-cache"
    first = run(cli, "snapshot", "export", "./-db", "test.gcs", view)
    run(cli, "snapshot", "import", "destination", "test.gcs", "--branch", "--no-cache", error=True)
    loaded = run(cli, "snapshot", "import", "destination", "test.gcs", view)
    fresh = run(cli, "verify", "destination", view, "--no-cache")
    assert fresh["snapshot"] == loaded["snapshot"] == first["snapshot"]
    assert fresh["stats"]["test_executions"] == 1
    run(cli, "verify", "destination", view, "--branch", "main", error=True)
    run(cli, "verify", "destination", "--branch=", error=True)
