"""Install a locked graph dependency, review a transitive upgrade and replay offline."""

import argparse
import contextlib
import http.server
import json
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
import group_jsonl
from agent import Client

parser = argparse.ArgumentParser()
parser.add_argument("--bin", required=True, type=Path)
tools = parser.parse_args().bin
cli, mcp = tools / "graphc", tools / "graph-mcp"
app = examples / "packages" / "app.json"
library = examples / "packages" / "math.json"
caller = examples / "packages" / "caller.json"
spec = "--allow-spec-changes"
inc = "20000000-0000-4000-8000-000000000001"
twice = "20000000-0000-4000-8000-000000000002"
compute = "90000000-0000-4000-8000-000000000001"


def run(*args, data="", code=0, error=None):
    if error:
        code = 1
    if isinstance(data, Path):
        data = data.read_text()
    if not isinstance(data, str):
        data = json.dumps(data)
    command = subprocess.run(
        [cli, *args], input=data, text=True, capture_output=True, timeout=90, check=False
    )
    assert command.returncode == code, (args, command)
    assert not (command.stdout if code == 1 else command.stderr)
    result = json.loads(command.stderr if code == 1 else command.stdout)
    if error:
        assert result["error"] == error, result
    return result


def package(*args, **kwargs):
    return run("package", *args, **kwargs)


def write(path, obj):
    path.write_text(json.dumps(obj))
    return path


@contextlib.contextmanager
def serve(directory):
    requests = []

    class Registry(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(self.path)
            name = self.path.rsplit("/", 1)[-1]
            if self.path.startswith("/redirect/"):
                self.send_response(302)
                self.send_header("Location", "/registry/" + name)
                self.end_headers()
                return
            file = directory / name
            if not file.is_file():
                self.send_error(404)
                return
            data = file.read_bytes()
            if self.path.startswith("/corrupt/") and name.endswith(".gcp"):
                data = data[:-1] + bytes([data[-1] ^ 1])
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Registry) as server:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}", requests
        finally:
            server.shutdown()
            thread.join()


def check_sources(root, directory, index, config, first, lock):
    mirror = root / "mirror"
    options = ["--index", index, "--store", mirror]
    # The source opt-in is an operator decision. No graph controls URLs or paths.
    for source in (
        "http://example.invalid",
        "file:///tmp",
        "ftp://test",
        "https://a@b",
        "https://host?key",
    ):
        package("fetch", source, *options, "--allow-loopback", error="package_source")
    with serve(directory) as (base, requests):
        package("fetch", base, *options, error="package_source")
        assert requests == []
        options.append("--allow-loopback")
        package("fetch", base + "/redirect", *options, error="package_fetch")
        assert len(requests) == 1
        package("fetch", base + "/corrupt", *options, error="package_digest")
        assert not list(mirror.glob("*.index.json"))
        remote = root / "remote.json"
        opened = package("fetch", base + "/registry", *options, "--config", remote)
        assert opened["index"] == index
        requests.clear()
        package("fetch", base + "/registry", *options)
        assert requests == [f"/registry/{index}.index.json"]
        requests.clear()
        db = root / "from-remote.sqlite"
        result = package("install", db, "--packages", remote, "--locked", lock, spec)
        assert result["ok"] and not requests
    # Retain exact content digests when restored into a separate store.
    assert run("run", db, "--root", inc, "--", "41")["result"] == 42
    local = root / "local"
    restored = package("fetch", directory, "--index", index, "--store", local)
    assert restored["index"] == index
    assert (local / first).read_bytes() == (mirror / first).read_bytes()
    # Corrupt or redirected files are never silently reused.
    contents = (mirror / first).read_bytes()
    (mirror / first).write_bytes(contents[:-1])
    package(
        "install",
        root / "corrupt.sqlite",
        "--packages",
        remote,
        "--locked",
        lock,
        spec,
        error="package_digest",
    )
    (mirror / first).unlink()
    (mirror / first).symlink_to(directory / first)
    package(
        "install",
        root / "corrupt.sqlite",
        "--packages",
        remote,
        "--locked",
        lock,
        spec,
        error="package_file",
    )
    index_file = mirror / (index + ".index.json")
    index_file.write_bytes(index_file.read_bytes() + b" ")
    package("resolve", "--packages", remote, "--locked", lock, error="package_digest")
    # The path in a launcher configuration is relative to that file.
    data = json.loads(config.read_text())
    data["sources"][0]["directory"] = "local"
    relative = write(root / "relative.json", data)
    assert package("resolve", "--packages", relative, "--locked", lock)["lock"] == json.loads(
        lock.read_text()
    )


def check_mcp(root, config, lock, expected):
    database = root / "mcp.sqlite"
    with Client(mcp, database) as client:
        assert not client.call("packages")["installed"]
        assert client.call("package_catalog", error=True)["error"] == "package_source"
    with Client(mcp, database, "--packages", config) as client:
        call = client.call
        assert call("describe", topic="packages")["trusted_releases"] == 2
        assert call("package_catalog", name="demo.math", limit=1)["next"] == 1
        assert call("package_catalog", name="absent")["total"] == 0
        assert call("package_resolve", manifest=json.loads(app.read_text()))["lock"] == expected
        assert call("package_install", lock=lock, error=True)["error"] == "protected"
        assert call("package_resolve", lock=lock, source="/tmp", error=True)["error"] == "field"
    with Client(mcp, database, "--packages", config, spec, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        install = call("package_install", tx=tx, lock=lock)
        assert not install["staged"] and not call("packages", tx=tx)["installed"]
        assert call(
            "package_install", tx=tx, preview=False, lock=lock, if_review=install["review"]
        )["staged"]
        state = call("packages", tx=tx, verbose=True, include_lock=True)
        assert state["lock"] == lock and state["items"][0]["exports"]["twice"] == twice
        assert state["items"][0]["interface"]["exports"]["inc"]["contracts"]
        assert not call("packages")["installed"]
        assert call("commit", tx=tx)["ok"]
        tx = call("begin")["tx"]
        assert call("mutate", tx=tx, id=inc, name="spoof", error=True)["error"] == "package_digest"
        proposal = call("package_update", tx=tx)
        assert not proposal["staged"] and proposal["compatibility"]["checked"] == 2
        # A real edit makes the earlier review stale, even on the same
        # transaction and with the exact same selected releases.
        call("batch", tx=tx, changes=json.loads(caller.read_text())["changes"])
        stale = call("stage_review", tx=tx, review=proposal["review"], error=True)
        assert stale["error"] == "conflict"
        assert call("packages", tx=tx, include_lock=True)["lock"] == lock
        reviewed = call("package_update", tx=tx)
        assert reviewed["review"] != proposal["review"]
        assert reviewed["lock_digest"] == proposal["lock_digest"]
        # A reviewed plan cannot substitute an old cached artifact for
        # damaged source bytes. Restore the test fixture before retrying.
        source = json.loads(config.read_text())["sources"][0]
        digest = expected["packages"]["demo.math"]["digest"]
        artifact = Path(source["directory"]) / (digest + ".gcp")
        original = artifact.read_bytes()
        try:
            artifact.write_bytes(original[:-1])
            failed = call("stage_review", tx=tx, review=reviewed["review"], error=True)
            assert failed["error"] == "package_digest"
            assert call("packages", tx=tx, include_lock=True)["lock"] == lock
            assert call("execute", tx=tx, id=compute, args=[40])["result"] == 42
        finally:
            artifact.write_bytes(original)
        assert call("stage_review", tx=tx, review=reviewed["review"])["staged"]
        assert (
            call("stage_review", tx=tx, review=reviewed["review"], error=True)["error"] == "review"
        )
        assert call("package_update", tx=tx, error=True)["error"] == "package_transaction"
        assert call("packages", tx=tx, include_lock=True)["lock"] == expected
        assert call("execute", tx=tx, id=compute, args=[40])["result"] == 42
        assert call("packages", include_lock=True)["lock"] == lock
        # A second writer can still plan a removal on the old head, which
        # has no consumer. Publishing the upgrade and caller together must
        # prevent that stale removal from changing either of them.
        with Client(mcp, database, "--packages", config, spec) as peer:
            other = peer.call("begin")["tx"]
            root_without_math = dict(lock["root"], dependencies={})
            removal = peer.call(
                "package_update", tx=other, manifest=root_without_math, preview=False
            )
            assert removal["staged"]
            assert peer.call("packages", tx=other)["total"] == 0
            assert call("commit", tx=tx)["ok"]
            assert peer.call("commit", tx=other, error=True)["error"] == "conflict"
            assert peer.call("packages", tx=other)["total"] == 0
            assert peer.call("packages", include_lock=True)["lock"] == expected
            assert peer.call("execute", id=compute, args=[40])["result"] == 42
            peer.call("abort", tx=other)
        assert call("packages", include_lock=True)["lock"] == expected
        assert call("package_update", lock=lock, error=True)["error"] == "package_version"
    # No index or source grants are needed to inspect or execute an installed graph.
    with Client(mcp, database) as client:
        assert client.call("packages", include_lock=True)["lock"] == expected
        assert client.call("execute", id=compute, args=[40])["result"] == 42
    methods = ["graph." + name for name in ("package_install", "stage_review", "begin", "abort")]
    with Client(
        mcp, root / "limited.sqlite", "--packages", config, spec, "--tools", ",".join(methods)
    ) as client:
        assert {tool["name"] for tool in client.rpc("tools/list", {})["tools"]} == set(methods)
        review = client.call("package_install", lock=lock)["review"]
        tx = client.call("begin")["tx"]
        assert client.call("stage_review", tx=tx, review=review)["staged"]
        client.call("abort", tx=tx)


def check_stream_package(root):
    """A nested stream works offline, but changing it needs a supported proof."""
    producer, consumer = root / "stream.sqlite", root / "report.sqlite"
    directory = root / "streams"
    module = "6b000000-0000-4000-8000-000000000016"
    graph = group_jsonl.program()
    export = {
        "target": group_jsonl.STREAM,
        "interface": {"params": [group_jsonl.MUT, "i64", "bool"], "result": "bool"},
        "effects": group_jsonl.IO,
    }
    api = {"format": "graphc.exports/1", "interface": {"exports": {"group": export}}}
    graph["changes"].append(
        {"op": "graph.create", "args": {"kind": "module", "id": module, "payload": api}}
    )
    run("apply", producer, spec, data=graph)
    manifest = {
        "format": "graphc.package/1",
        "name": "stream",
        "module": module,
        "version": "1.0.0",
        "dependencies": {},
    }
    report = write(
        root / "report.json",
        {
            "format": manifest["format"],
            "name": "report",
            "version": "1.0.0",
            "dependencies": {"stream": "^1.0.0"},
        },
    )
    library_manifest = root / "stream.json"

    def pack_version(version):
        manifest["version"] = version
        path = write(library_manifest, manifest)
        package("pack", producer, "--store", directory, "--manifest", path)
        sources = root / (version + ".json")
        package("index", directory, "--config", sources)
        return ["--packages", sources, spec]

    def edit(**kwargs):
        args = {"id": group_jsonl.HEX, **kwargs}
        run("apply", producer, spec, data={"changes": [{"op": "graph.mutate", "args": args}]})

    def execute(*extra):
        result = run(
            "run",
            consumer,
            "--root",
            group_jsonl.STREAM,
            "--stdin",
            "--stdout",
            "--stream",
            "--lines",
            "--chunk-bytes",
            "48",
            *extra,
            "--",
            "[]",
            data='{"key":"地方🦊","value":12}\n{"value":-7,"key":"地方🦊"}',
        )
        assert result == {"key": "地方🦊", "values": [-7, 12]}, result

    package("install", consumer, "--manifest", report, *pack_version("1.0.0"))
    execute()
    edit(name="decode_digit")
    renamed = package("update", consumer, *pack_version("1.0.1"))
    assert renamed["ok"] and renamed["compatibility"]["checked"] == 0
    before = package("status", consumer)
    edit(body=["add", group_jsonl.hex_digit(), 0])
    update = pack_version("1.0.2")
    for extra in ([], ["--no-cache"]):
        blocked = package("update", consumer, *update, *extra, code=2)
        assert not blocked["ok"] and not blocked["staged"]
        (comparison,) = blocked["compatibility"]["comparisons"]
        assert comparison["status"] == "unsupported", blocked
        assert package("status", consumer) == before
        execute(*extra)


def exercise(root):
    producer = root / "math.sqlite"
    consumer = root / "consumer.sqlite"
    directory = root / "artifacts"
    config = root / "sources.json"
    old_config = root / "original.json"
    lock_path = root / "graphc.lock"
    run("apply", producer, data=examples / "release.json")
    run("apply", producer, spec, data=examples / "release-api.json")
    pack = ["pack", producer, "--store", directory, "--manifest"]
    initial = package(*pack, library, "--policy", "critical")
    assert package(*pack, library, "--no-cache")["file"] == initial["file"]
    original = package("index", directory, "--config", old_config)
    assert original["index"] == package("index", directory)["index"]
    pinned = package("resolve", "--manifest", app, "--packages", old_config, "--out", lock_path)
    assert str(root).encode() not in lock_path.read_bytes()
    lock = json.loads(lock_path.read_text())
    assert pinned["lock"] == lock
    args = ["install", consumer, "--locked", lock_path, "--packages", old_config]
    package(*args, error="protected")
    assert not consumer.exists()
    installed = package(*args, spec)
    assert installed["committed"] == 2 and installed["lock_digest"] == pinned["lock_digest"]
    assert installed["verification"]["stats"]["test_executions"] == 2
    assert installed["publication"]["stats"]["test_executions"] == 0
    assert package(*args, spec)["unchanged"]
    assert package("status", consumer)["commit"] == 2
    assert not run("call", consumer, "graph.exports")["items"]
    run("apply", consumer, data=caller)
    old = package("status", consumer)
    assert run("run", consumer, "--root", compute, "--", "40")["result"] == 42
    assert package("lock", consumer)["lock"] == lock
    bad = json.loads(lock_path.read_text())
    bad["packages"]["demo.math"]["digest"] = "0" * 64
    package(
        "resolve",
        "--packages",
        old_config,
        "--locked",
        write(root / "bad.json", bad),
        error="lockfile",
    )
    # Equivalent change to a callee. The caller must be checked as well.
    run("apply", producer, data=examples / "packages" / "increment-rewrite.json")
    newer = package(*pack, examples / "packages" / "math-1.1.0.json")
    assert newer["file"] != initial["file"]
    second = package("index", directory, "--config", config)
    assert second["index"] != original["index"] and second["count"] == 2
    resolved = package("resolve", "--manifest", app, "--packages", config)
    assert resolved["lock"]["packages"]["demo.math"] == newer["release"]
    # Resolution is independent of the order and location of trusted sources.
    recent = root / "recent"
    recent.mkdir()
    (recent / newer["file"]).write_bytes((directory / newer["file"]).read_bytes())
    other = package("index", recent)["config"]
    merged = json.loads(old_config.read_text())
    merged["sources"].extend(other["sources"])
    combined = root / "combined.json"
    for _ in range(2):
        write(combined, merged)
        assert package("resolve", "--manifest", app, "--packages", combined) == resolved
        assert package("resolve", "--locked", lock_path, "--packages", combined) == pinned
        merged["sources"].reverse()
    merged["sources"].extend(other["sources"])
    write(combined, merged)
    package("resolve", "--manifest", app, "--packages", combined, error="package_source")
    assert package("resolve", "--manifest", app, "--packages", old_config) == pinned
    assert package("resolve", "--locked", lock_path, "--packages", config) == pinned
    assert package("install", consumer, "--manifest", app, "--packages", config, spec)["unchanged"]
    upgrade = ["update", consumer, "--packages", config, spec]
    proposal = package(*upgrade, "--preview")
    assert not proposal["staged"] and proposal["compatibility"]["checked"] == 2
    assert proposal["compatibility"]["stats"]["solver_checks"] > 0
    for extra, warm in (([], True), (["--no-cache"], False)):
        repeated = package(*upgrade, "--preview", *extra)
        gate = repeated["compatibility"]
        assert repeated["review"] == proposal["review"]
        assert (gate["stats"]["solver_checks"] == 0) == warm
        assert all(item["status"] == "proven" for item in gate["comparisons"])
    # Even when two branches point at the same commit, a review is local
    # to the branch that requested it.
    run("call", consumer, "graph.branch", data={"name": "candidate"})
    other_branch = package(*upgrade, "--branch", "candidate", "--preview")
    assert other_branch["review"] != proposal["review"]
    package(*upgrade, "--if-review", other_branch["review"], error="conflict")
    rejected = package(*upgrade, "--policy", "critical", code=2)
    assert not rejected["ok"] and not rejected["staged"]
    assert package("status", consumer) == old
    published = package(*upgrade, "--if-review", proposal["review"])
    assert published["ok"] and published["committed"] > old["commit"]
    assert package("lock", consumer) == resolved
    assert package("lock", consumer, "--branch", "candidate") == pinned
    assert package("lock", consumer, "--snapshot", str(old["commit"])) == pinned
    package(*upgrade, "--locked", lock_path, error="package_version")
    assert run("run", consumer, "--root", compute, "--no-cache", "--", "40")["result"] == 42
    check_sources(root, directory, second["index"], config, initial["file"], lock_path)
    check_mcp(root, config, lock, resolved["lock"])
    # Full graph archives carry the package installation, including pins.
    archive, replica = root / "archive.gcs", root / "copy.sqlite"
    run("snapshot", "export", consumer, archive)
    run("snapshot", "import", replica, archive, error="protected")
    run("snapshot", "import", replica, archive, spec)
    assert package("lock", replica) == resolved
    assert run("run", replica, "--root", compute, "--", "40")["result"] == 42


with tempfile.TemporaryDirectory() as work:
    exercise(Path(work))
    check_stream_package(Path(work))
