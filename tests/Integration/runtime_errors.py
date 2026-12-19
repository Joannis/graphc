"""Check linked commands and isolated host/runtime faults without running graph code here."""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples"))
from agent import Client


def child(command, *, status=0, fault=None, broken=None, stdin=subprocess.DEVNULL):
    """Provide a closed pipe reader so the first real write observes EPIPE."""
    streams = dict(stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    writer = None
    if broken:
        reader, writer = os.pipe()
        os.close(reader)
        streams[broken] = writer
    try:
        proc = subprocess.run(
            command, **streams, check=False, stdin=stdin, timeout=15,
            env={**os.environ, "GRAPHC_TEST_IO": fault or ""},
        )
    finally:
        if writer is not None:
            os.close(writer)
    assert proc.returncode == status, (command, fault, proc)
    if status:
        assert not proc.stdout, proc
        return json.loads(proc.stderr)["error"] if proc.stderr else None
    assert not proc.stderr, proc
    return proc.stdout


def exercise_console(cli, temp):
    for action in ("version", "help"):
        assert child([cli, action], broken="stdout", status=1) == "output"
    session = [cli, "session", temp / "control.sqlite"]
    assert child(session) == b""
    # A directory is a valid open descriptor but a read error, never clean EOF.
    directory = os.open(temp, os.O_RDONLY | os.O_DIRECTORY)
    try:
        assert child(session, stdin=directory, status=1) == "input"
    finally:
        os.close(directory)
    # A complete-looking prefix followed by EAGAIN on a nonblocking pipe is
    # neither EOF nor a complete request. Do not execute or reply to it.
    reader, writer = os.pipe()
    try:
        os.set_blocking(reader, False)
        os.write(writer, b'{"op":"graph.describe","args":{"topic":"flow"}}')
        assert child(session, stdin=reader, status=1) == "input"
    finally:
        os.close(reader)
        os.close(writer)
    # Even delivery of a recoverable diagnostic can fail. The session must stop.
    with tempfile.TemporaryFile() as requests:
        requests.write(b'{}\n{}\n')
        requests.seek(0)
        assert child(session, stdin=requests, broken="stdout", status=1) == "output"


def exercise_app(mcp, directory, template):
    directory.mkdir()
    flags = ["--project", directory, "--jobs", "1", "--allow-spec-changes", "--structured-only"]
    with Client(mcp, None, *flags) as agent:
        agent.call("app_init", template=template)
        preview = agent.call("app_obligations" if template == "tasks" else "app_preview")
        assert preview["stats"]["test_executions"] > 0
        installed = agent.call("app_build", if_review=preview["review"])
        checked = agent.call("app_test", locked=True)
        assert checked["snapshot"] == installed["snapshot"] == preview["snapshot"]
        assert checked["stats"]["test_executions"] == 0
        review = agent.call("app_preview", locked=True)["review"]
        warm = agent.call("app_build", if_review=review, locked=True)
        assert warm["stats"]["query_reused"] > 0
        assert warm["stats"]["test_executions"] == 0
        run = agent.call("app_run", locked=True)
        assert run["result"] == 42 and run["stats"]["external_calls"] == 0
    assert child([warm["binary"]]) == b"42\n"
    with Client(mcp, None, *flags, "--no-cache") as agent:
        review = agent.call("app_preview", locked=True)["review"]
        fresh = agent.call("app_build", if_review=review, locked=True)
        assert fresh["stats"]["query_reused"] == 0
        assert fresh["stats"]["test_executions"] > 0
        for key in ("snapshot", "entry", "artifact", "lock_digest"):
            assert fresh[key] == warm[key], key
    program = fresh["binary"]
    assert child([program]) == b"42\n"
    assert child([program], status=3, broken="stdout") == "output"
    if template == "command":
        launch = [mcp.with_name("graphc"), "run", "--project", directory, "--locked",
                  "--standalone"]
        assert child(launch) == b"42\n"
        assert child(launch, status=3, broken="stdout") == "output"
    if template == "tasks":
        assert child([program, "--task-stats"], status=3, broken="stderr") is None


def exercise_io(program, temp):
    command = [program, "--grant", "read", "--grant", "acquire"]
    expected = {"calls": [{"case": 0, "name": "read", "args": [], "result": 3.25}]}
    for fault in ("normal", "short"):
        path = temp / fault
        assert child([*command, "--record", path], fault=fault) == b"3.25\n"
        assert json.loads(path.read_bytes()) == expected
        assert child([*command, "--record", path], status=2) == "file"
        assert json.loads(path.read_bytes()) == expected
    for fault, status, reason in [
        ("write", 2, "file"), ("close", 2, "file"),
        ("clock", 3, "clock"), ("after_acquire", 3, "clock"),
        ("release", 2, "native_release_failed"),
        ("format", 2, "capability_limit"), ("truncate", 2, "capability_limit"),
    ]:
        path = temp / fault
        assert child([*command, "--record", path], fault=fault, status=status) == reason
        assert not path.exists(), fault
    assert child(command, fault="format", status=3) == "output"
    assert child(command, fault="truncate", status=3) == "output"
    assert child([*command, "--probe-stream"], broken="stdout", status=2) == "file"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    command = [
        args.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
        "-I", ROOT / "lib/Runtime", "-I", ROOT / "include",
    ]
    if args.sanitize:
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-fno-sanitize-recover=all"]
    with tempfile.TemporaryDirectory() as work:
        temp = Path(work)

        def build(name, *flags):
            source = Path(__file__).with_name(f"runtime_{name}_errors.c")
            binary = temp / name
            subprocess.run([*command, *flags, source, "-o", binary], check=True, timeout=45)
            return binary

        host = temp / "host"
        source = Path(__file__).with_name("runtime_host_errors.cpp")
        subprocess.run([args.cxx, "-std=c++20", *command[2:], source, "-o", host],
                       check=True, timeout=45)
        child([host])
        exercise_console(args.bin.resolve() / "graphc", temp)
        child([build("task")])
        assert child([build("scalar")], status=3) == "result"
        service = build("service")
        child([service])
        assert child([service, "clock"], status=3) == "clock"
        child([build("service", "-DGRAPHC_TRANSPORT")])
        exercise_io(build("io"), temp)
        for template in ("command", "tasks"):
            exercise_app(args.bin.resolve() / "graph-mcp", temp / template, template)


if __name__ == "__main__":
    main()
