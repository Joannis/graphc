"""Application projects use the same checked graph, worker and native host as explicit DB commands."""

import argparse
import hashlib
import http.client
import json
import os
import select
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client

parser = argparse.ArgumentParser()
parser.add_argument("--bin", required=True, type=Path)
tools = parser.parse_args().bin.resolve()
cli = tools / "graphc"
mcp = tools / "graph-mcp"
allow = "--allow-spec-changes"


def read(path):
    return json.loads(path.read_bytes())


def save(path, data):
    path.write_text(json.dumps(data) + "\n")


def run(directory, *args, error=None, failed=False, data=b"", selector=None):
    env = os.environ.copy()
    if selector:
        env["GRAPHC_PACKAGES"] = str(selector)
    p = subprocess.run(
        [cli, *args],
        check=False,
        cwd=directory,
        input=data,
        capture_output=True,
        timeout=160,
        env=env,
    )
    status = 1 if error else 2 if failed else 0
    assert p.returncode == status, (args, p.returncode, p.stderr[:500], p.stdout[:1200])
    result = json.loads(p.stderr if error else p.stdout)
    if error:
        assert result["error"] == error, result
    if failed:
        assert not result["ok"]
    return result


def same(warm, fresh):
    for key in ("snapshot", "entry", "lock_digest", "artifact", "native"):
        assert warm.get(key) == fresh.get(key), key
    assert warm["stats"]["query_reused"] > 0
    assert fresh["stats"]["query_reused"] == 0
    for key in ("test_executions", "compilation_executions"):
        assert warm["stats"][key] == 0 and fresh["stats"][key] > 0
    assert warm["stats"]["external_calls"] == fresh["stats"]["external_calls"] == 0


def reproducible(directory):
    producer = directory / "producer"
    producer.mkdir()
    run(producer, "init", "--template", "command", "--checked")
    run(producer, "build", "--reproducible", error="lockfile")
    run(producer, "install")
    warm = run(producer, "build", "--locked")
    original = run(producer, "build", "--reproducible")
    same(warm, original)
    assert warm["executable"] == original["executable"]
    assert not original["reproduction_verified"]
    assert original["link_executions"] == original["host_compile_executions"] == 1
    assert not original["native_cache_hit"]
    receipt = Path(original["build_receipt"])
    program = Path(original["binary"]).read_bytes()
    manifest = read(receipt)
    assert manifest["format"] == "graphc.native-build/1"
    assert manifest["inputs"]["lock"] == original["lock_digest"]
    assert manifest["link"]["objects"][0]["id"] == original["entry"]
    assert manifest["output"] == {
        "sha256": hashlib.sha256(program).hexdigest(),
        "object_set": original["artifact"],
        "bytes": len(program),
    }

    consumer = directory / "other checkout" / "consumer"
    shutil.copytree(producer, consumer, ignore=shutil.ignore_patterns(".graphc"))
    assert not (consumer / ".graphc").exists()
    portable = directory / "expected.json"
    shutil.copyfile(receipt, portable)
    rebuilt = run(consumer, "build", "--verify-build", portable, "--jobs", "2")
    assert rebuilt["reproduction_verified"] and rebuilt["build_digest"] == original["build_digest"]
    assert rebuilt["stats"]["query_reused"] == 0
    assert rebuilt["stats"]["test_executions"] > 0
    assert rebuilt["stats"]["compilation_executions"] > 0
    assert Path(rebuilt["build_receipt"]).read_bytes() == receipt.read_bytes()
    assert Path(rebuilt["binary"]).read_bytes() == program

    with Client(mcp, None, "--project", consumer, allow, "--structured-only") as agent:
        verified = agent.call("app_build", verify_build=manifest)
        assert verified["reproduction_verified"]
        assert verified["build_digest"] == rebuilt["build_digest"]
        assert verified["link_executions"] == verified["host_compile_executions"] == 1
        if warm.get("native_cache_hit") or (sys.platform == "darwin"
                and Path("/var/db/xcode_select_link").exists()
                and not Path("/usr/local/lib").exists()):
            ordinary = agent.call("app_build", locked=True)
            reused = agent.call("app_build", locked=True)
            assert reused["native_cache_hit"] and reused["link_executions"] == 0
            assert Path(ordinary["binary"]).read_bytes() == Path(reused["binary"]).read_bytes() == program

    previous = set((consumer / ".graphc" / "app").glob("build-*"))
    manifest["output"]["sha256"] = "0" * 64
    save(portable, manifest)
    rejected = run(consumer, "build", "--verify-build", portable, error="nonreproducible")
    assert "output.sha256" in rejected["message"]
    assert set((consumer / ".graphc" / "app").glob("build-*")) == previous
    shutil.copyfile(receipt, portable)
    source = consumer / "graph.json"
    source.write_bytes(source.read_bytes() + b"\n")
    rejected = run(consumer, "build", "--verify-build", portable, error="nonreproducible")
    assert "inputs.sources" in rejected["message"]
    assert set((consumer / ".graphc" / "app").glob("build-*")) == previous
    run(consumer, "build", "--wasm", "--reproducible", error="build_receipt")


def cancelled_export(directory):
    run(directory, "init", "--template", "command", "--checked")
    run(directory, "install")
    worker_dir = directory / "blocked worker"
    worker_dir.mkdir()
    server = worker_dir / "graph-mcp"
    shutil.copy2(mcp, server)
    ready = worker_dir / "ready"
    os.mkfifo(ready)
    worker = worker_dir / "graph-runner"
    worker.write_text(f"""#!{sys.executable}
import os
import signal
with open({str(ready)!r}, "wb") as stream:
    stream.write(str(os.getpid()).encode())
signal.pause()
""")
    worker.chmod(0o700)

    with os.fdopen(os.open(ready, os.O_RDWR | os.O_NONBLOCK), "rb") as event:
        with Client(server, None, "--project", directory, allow, "--structured-only") as agent:
            agent.sequence += 1
            request = agent.sequence
            agent.send({"jsonrpc": "2.0", "id": request, "method": "tools/call",
                        "params": {"name": "graph.app_build", "arguments": {"reproducible": True}}})
            assert select.select([event], [], [], 15)[0], "export verification did not start"
            pid = int(os.read(event.fileno(), 20))
            agent.send({"jsonrpc": "2.0", "method": "notifications/cancelled",
                        "params": {"requestId": request}})
            # An unpinned request runs after the cancelled publication.
            assert agent.call("search", kind="function", limit=1)["items"]
            assert not (directory / ".graphc" / "app" / "build-receipt.json").exists()
            assert not list((directory / ".graphc" / "app").glob("build-*"))
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                pass
            else:
                raise AssertionError("cancelled application build leaked a verification worker")
    assert run(directory, "build", "--locked")["link_executions"] == 1


def command(directory):
    run(directory, "init", "--template", "bad", error="application")
    assert not list(directory.iterdir())
    run(directory, "init", "--template", "command", "--name", "tiny.app")
    run(directory, "init", "--template", "command", error="exists")
    lock = directory / "graphc.lock"
    source = directory / "graph.json"
    tests = directory / "tests.json"
    part = directory / "src"
    part.mkdir()
    run(part, "build", "--locked", error="lockfile")
    preview = run(part, "install", "--preview")
    assert not preview["written"] and not lock.exists()
    assert preview["mutation_testing"]["subjects"][0]["id"] == preview["entry"]
    assert "mutation_testing" not in run(part, "test", "--no-mutation-testing")
    assert run(part, "run")["result"] == 42
    assert not lock.exists()
    first = run(directory, "build", "--if-review", preview["review"])
    assert first["written"] and first["committed"] and lock.exists()
    assert run(directory, "run", "--standalone") == 42
    warm = run(part, "build", "--locked")
    assert warm["committed"] == first["committed"] and warm["unchanged"]
    same(warm, run(part, "build", "--locked", "--no-cache"))
    original = read(source)
    proposal = run(directory, "build", "--preview")
    save(source, original)
    run(directory, "build", "--if-review", proposal["review"], error="conflict")
    assert run(directory, "test")["unchanged"]
    original["changes"][0]["args"]["payload"]["body"] = ["block", ["return", 43]]
    save(source, original)
    failed = run(directory, "build", failed=True)
    assert failed["stats"]["test_executions"] == 1
    assert run(directory, "run", first["database"], "--root", first["entry"])["result"] == 42
    cases = read(tests)
    cases["changes"][0]["args"]["expected"] = 43
    save(tests, cases)
    changed = run(directory, "install")
    assert changed["snapshot"] != first["snapshot"]
    assert run(directory, "run")["result"] == 43
    original_lock = lock.read_bytes()
    pins = read(lock)
    pins["root"]["version"] = "1.2.0"
    save(lock, pins)
    run(directory, "test", error="lockfile")
    lock.write_bytes(original_lock)
    with Client(mcp, None, "--project", directory, allow, "--structured-only") as agent:
        assert agent.call("app_run")["result"] == 43
        tx = agent.call("begin")["tx"]
        agent.call("mutate", tx=tx, id=first["entry"], name="Independent")
        agent.call("commit", tx=tx)
    run(directory, "build", error="conflict")
    assert lock.read_bytes() == original_lock


def imports(directory):
    workspace = directory / "packages"
    workspace.mkdir()
    application = directory / "tool"
    application.mkdir()
    for name in ("local.math", "local.strings"):
        run(workspace, "package", "init", name)
    catalog = run(workspace, "package", "build")["sources"]
    config = application / "graphc.app.json"
    with Client(
        mcp, None, "--project", application, "--packages", catalog, "--structured-only"
    ) as agent:
        assert agent.call("app_init", template="command", error=True)["error"] == "protected"
        assert not config.exists()
    with Client(
        mcp, None, "--project", application, "--packages", catalog, allow, "--structured-only"
    ) as agent:
        tools = {t["name"] for t in agent.rpc("tools/list", {})["tools"]}
        assert all(
            "graph.app_" + name in tools
            for name in ("init", "test", "build", "add", "install", "preview", "run", "obligations")
        )
        assert agent.call("describe", topic="packages")["application"]["enabled"]
        created = agent.call("app_init", template="command", checked=True)
        assert created["application"]["format"] == "graphc.app/2"
        assert agent.call("app_obligations")["semantic_obligations"]["enabled"]
        deps = {"local.math": "^0.1.0", "local.strings": "*"}
        review = agent.call("app_add", packages=deps)
        assert not review["written"] and not (application / "graphc.lock").exists()
        applied = run(
            application,
            "add",
            "local.math@^0.1.0",
            "local.strings",
            "--if-review",
            review["review"],
            selector=catalog,
        )
        assert applied["snapshot"] == review["snapshot"]
        assert agent.call("packages")["installed"]
        run(application, "add", "local.math", error="exists")
        run(application, "add", "no.such.package", error="resolution")
        assert read(application / "package.json")["dependencies"] == deps
        graph = read(application / "graph.json")
        graph["changes"][0]["args"]["payload"]["body"] = ["block", ["return", ["call", "$id", 42]]]
        save(application / "graph.json", graph)
        descriptor = read(config)
        descriptor["imports"] = {"id": ["local.math", "missing"]}
        save(config, descriptor)
        assert agent.call("app_test", error=True)["error"] == "package_import"
        descriptor["imports"]["id"][1] = "identity"
        save(config, descriptor)
        proposal = run(application, "install", "--preview")
        installed = agent.call("app_install", if_review=proposal["review"])
        assert installed["committed"] and agent.call("app_test")["unchanged"]
        assert agent.call("app_run")["result"] == 42
        built = agent.call("app_build", locked=True)
        assert Path(built["binary"]).is_file()
        assert agent.call("app_build", path="elsewhere", error=True)["error"] == "field"
    with Client(mcp, installed["database"], allow) as agent:
        assert agent.call("app_test", error=True)["error"] == "application"
    with Client(mcp, None, "--project", application, "--structured-only") as agent:
        assert agent.call("app_run")["result"] == 42
        assert agent.call("app_build", error=True)["error"] == "protected"
    restored = directory / "restored"
    shutil.copytree(application, restored, ignore=shutil.ignore_patterns(".graphc"))
    run(restored, "install", "--locked", error="lockfile")
    rebuilt = run(restored, "build", "--locked", "--packages", catalog)
    assert rebuilt["snapshot"] == built["snapshot"] and rebuilt["artifact"] == built["artifact"]
    one = next((restored / ".graphc/app/catalog").glob("*.gcp"))
    one.write_bytes(b"bad")
    run(restored, "test", error="package_digest")


def byte_fixtures(directory):
    run(directory, "init", "--template", "command")
    graph = read(directory / "graph.json")
    signature = {
        "params": [{"view": "bytes"}],
        "result": "bytes",
        "buffers": {"inputs": [64], "result": 64, "lifetime": "call"},
    }
    caps = {"demo.bytes": signature}
    graph["changes"][0]["args"]["payload"] = {
        "interface": {"params": signature["params"], "result": "bytes"},
        "effects": "infer",
        "capabilities": caps,
        "body": [
            "block",
            ["do", ["emit_bytes", ["input_view"]]],
            ["return", ["external", "demo.bytes", ["arg", 0]]],
        ],
    }
    save(directory / "graph.json", graph)
    path = directory / "tests.json"
    tests = read(path)
    value = {"graphc.bytes/1": ["GET /", "π\r\n", 0, 255]}
    call = {"case": 0, "name": "demo.bytes", "args": [value], "result": value}
    tape = {"format": "graphc.replay/2", "capabilities": caps, "calls": [call]}
    tests["changes"][0]["args"].update(
        args=[value], expected=value, replay=tape, input=value, expected_output=value
    )
    save(path, tests)
    first = run(directory, "install")
    assert first["stats"]["external_replayed"] == 1
    value.clear()
    value["hex"] = ("GET /π\r\n".encode() + bytes([0, 255])).hex()
    save(path, tests)
    warm = run(directory, "test")
    assert warm["snapshot"] == first["snapshot"] and warm["unchanged"]
    assert not warm["stats"]["test_executions"] and not warm["stats"]["external_replayed"]
    fresh = run(directory, "test", "--no-cache")
    assert fresh["snapshot"] == warm["snapshot"] and not fresh["stats"]["query_reused"]
    assert fresh["stats"]["test_executions"] == fresh["stats"]["external_replayed"] == 1
    for parts in ([-1], [256], [True], [{}], "string"):
        tests["changes"][0]["args"]["expected"] = {"graphc.bytes/1": parts}
        save(path, tests)
        run(directory, "test", error="bytes_fixture")


def service(directory):
    run(directory, "init", "--template", "service", "--checked")
    assert read(directory / "graphc.app.json")["imports"]["current"] == [
        "std.resource",
        "current_action",
    ]
    preview = run(directory, "build", "--preview", "--jobs", "2")
    built = run(directory, "build", "--if-review", preview["review"], "--jobs", "2")
    assert built["kind"] == "service" and built["entry"] == preview["entry"]
    checked = run(directory, "obligations", "--locked")
    assert not checked["written"] and checked["semantic_obligations"]["enabled"]
    assert checked["semantic_obligations"] == built["semantic_obligations"]
    step = run(directory, "run")
    assert step["mode"] == "service_step" and step["result"]["action"]["kind"] == "bind"
    assert not step["stats"]["external_calls"]
    with Client(mcp, None, "--project", directory, "--structured-only") as agent:
        assert (
            agent.call("app_obligations", locked=True)["semantic_obligations"]
            == checked["semantic_obligations"]
        )
        assert agent.call("app_run", locked=True)["result"] == step["result"]
        fixture = read(directory / "tests.json")["changes"][2]["args"]
        response = agent.call("app_run", args=fixture["args"], input=fixture["input"])
        capture = agent.call("output", digest=response["output"]["digest"], offset=1)
        assert capture["data"] == fixture["expected_output"][1:]
        agent.call("app_run")
        assert agent.call("output", digest=capture["digest"], error=True)["error"] == "output"
    with subprocess.Popen(
        [cli, "run", "--locked", "--", "--listen", "127.0.0.1:0", "--max-connections", "2"],
        cwd=directory,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        start_new_session=True,
    ) as server:
        try:
            assert select.select([server.stdout], [], [], 80)[0]
            line = server.stdout.readline()
            assert line, (server.poll(), server.stderr.read()[:500])
            endpoint = json.loads(line)
            for method in ("GET", "HEAD"):
                connection = http.client.HTTPConnection("127.0.0.1", endpoint["port"], timeout=8)
                connection.request(method, "/")
                response = connection.getresponse()
                assert response.status == 200 and response.getheader("Content-Length") == "19"
                assert response.read() == (b"Hello from GraphC!\n" if method == "GET" else b"")
                connection.close()
            output, err = server.communicate(timeout=10)
            assert server.returncode == 0 and not err and json.loads(output)["connections"] == 2
        finally:
            if server.poll() is None:
                server.terminate()
                server.wait(timeout=12)


if __name__ == "__main__":
    os.environ.pop("GRAPHC_PACKAGES", None)
    for check in (command, reproducible, cancelled_export, imports, byte_fixtures, service):
        with tempfile.TemporaryDirectory() as work:
            os.environ["XDG_CACHE_HOME"] = str(Path(work) / "cache")
            check(Path(work))
