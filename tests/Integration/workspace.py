"""Build, review and audit real multi-package workspaces through CLI and MCP."""

import argparse
import contextlib
import fcntl
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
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


def run(directory, *args, error=None, failed=False):
    p = subprocess.run(
        [cli, *args], cwd=directory, text=True, capture_output=True, timeout=100, check=False
    )
    status = 1 if error else 2 if failed else 0
    assert p.returncode == status, (args, p.returncode, p.stderr, p.stdout[:1200])
    data = json.loads(p.stderr if error else p.stdout)
    if error:
        assert data["error"] == error, data
    elif failed:
        assert not data["ok"], data
    return data


def package(directory, *args, **kwargs):
    return run(directory, "package", *args, **kwargs)


def unchanged(report):
    stats = report["stats"]
    assert stats["query_reused"] > 0
    for key in ("test_executions", "compilation_executions", "solver_checks", "external_calls"):
        assert stats[key] == 0, stats


def local(directory):
    lock = directory / "graphc.workspace.lock"
    descriptor = directory / "graphc.workspace.json"
    first = package(directory, "init", "example.base", "--version", "1.2.0")
    assert first["members"] == 1
    original = descriptor.read_bytes()
    package(directory, "init", "example.base", error="exists")
    package(directory, "init", "../outside", error="manifest")
    package(directory, "init", "graphc.workspace.lock", error="workspace")
    package(directory, "init", "a" * 70, error="workspace")
    assert original == descriptor.read_bytes()
    member = directory / "example.other"
    package(directory, "init", "example.other")
    path = member / "package.json"
    args = ("add", "example.base@^1.0.0", "--to", "example.other")
    proposal = package(directory, *args)
    assert not proposal["written"] and not lock.exists()
    assert read(path)["dependencies"] == {}
    test_path = member / "tests.json"
    tests = read(test_path)
    tests["changes"][0]["args"].update(args=[100], expected=100)
    save(test_path, tests)
    package(directory, *args, "--if-review", proposal["review"], error="conflict")
    assert read(path)["dependencies"] == {} and not lock.exists()
    proposal = package(directory, *args)
    applied = package(directory, *args, "--if-review", proposal["review"])
    assert applied["written"] and read(path)["dependencies"] == {"example.base": "^1.0.0"}
    assert applied["lock_digest"] == proposal["lock_digest"]
    package(directory, *args, error="exists")
    package(directory, "add", "example.other", "--to", "example.base", error="resolution")
    package(
        directory, "upgrade", "example.base@^9.0.0", "--to", "example.other", error="resolution"
    )
    package(directory, "add", "missing", error="resolution")
    # Call an imported export through its stable UUID. Relate the consumer's
    # law to the public dependency guarantee instead of opening private bodies.
    base = directory / "example.base"
    public = read(base / "exports.json")["exports"]["identity"]
    claim = read(base / "contracts.json")["changes"][0]["args"]["id"]
    graph = read(member / "graph.json")
    fn = graph["changes"][0]["args"]
    fn["payload"]["body"] = ["block", ["return", ["call", public, ["arg", 0]]]]
    save(member / "graph.json", graph)
    laws = read(member / "contracts.json")
    laws["changes"][0]["args"]["payload"]["contract"]["assumptions"] = [claim]
    save(member / "contracts.json", laws)
    package(directory, "build", "--locked", error="lockfile")
    # Discover from a subdirectory, preview and pin the complete verified graph.
    plan = package(member, "preview", "--include-lock", "--verbose")
    assert len(plan["changes"]) == 1 and plan["changes"][0]["name"] == "example.other"
    assert plan["members"][0]["name"] == "example.base"
    assert plan["members"][1]["interface"]["exports"]["identity"]["effects"] == []
    package(directory, "build", "--if-review", plan["review"], "-O2", error="conflict")
    package(
        directory, "build", "--if-review", plan["review"], "--solver-ms", "4000", error="conflict"
    )
    built = package(directory, "build", "--if-review", plan["review"])
    assert read(lock) == plan["lock"] and len(built["members"]) == 2
    assert built["obligations"] == 4 and built["checked"] == 2
    scoped = package(directory, "test", "example.base")
    assert [r["name"] for r in scoped["members"]] == ["example.base"]
    assert scoped["scope"] == "example.base" and scoped["unchanged"] and not scoped["changes"]
    warm = package(directory, "build", "--locked")
    unchanged(warm)
    fresh = package(directory, "test", "--no-cache")
    assert fresh["stats"]["test_executions"] >= 2 and not fresh["stats"]["query_reused"]
    audit = package(directory, "audit")
    for result in (warm, fresh, audit):
        assert (
            result["lock_digest"] == plan["lock_digest"] and result["snapshot"] == plan["snapshot"]
        )
    sources = Path(built["sources"])
    db = directory / "installed.sqlite"
    installed = package(directory, "install", db, "--packages", sources, "--locked", lock, allow)
    assert installed["ok"] and installed["lock_digest"] == built["lock_digest"]
    executed = run(directory, "run", db, "--root", fn["id"], "--", "71")
    assert executed["result"] == 71
    before = lock.read_bytes(), sources.read_bytes()
    tests["changes"][0]["args"]["expected"] = 101
    save(test_path, tests)
    failed = package(directory, "build", failed=True)
    assert failed["name"] == "example.other" and failed["results"][0]["status"] == "failed"
    assert before == (lock.read_bytes(), sources.read_bytes())
    # A test edit must rerun the changed obligation. It cannot grant an
    # unchanged consumer a new proof or silently change an installed graph.
    tests["changes"][0]["args"]["args"] = [101]
    save(test_path, tests)
    after = package(directory, "build")
    assert after["stats"]["test_executions"] == 1 and after["stats"]["solver_checks"] == 0
    assert after["stats"]["compilation_executions"] == 0
    assert after["changes"][0]["name"] == "example.other"
    assert package(directory, "status", db)["lock_digest"] == built["lock_digest"]
    again = package(directory, "test", "--no-cache")
    assert again["lock_digest"] == after["lock_digest"] and again["snapshot"] == after["snapshot"]
    # Recheck source files, the catalog bytes and the exact installation pins.
    corrupt = sources.parent / "catalog" / (after["members"][0]["digest"] + ".gcp")
    data = corrupt.read_bytes()
    corrupt.write_bytes(data + b"x")
    package(directory, "audit", error="package_digest")
    corrupt.write_bytes(data)
    saved = read(test_path)
    test_path.unlink()
    test_path.symlink_to(base / "tests.json")
    package(directory, "test", error="workspace")
    test_path.unlink()
    save(test_path, saved)
    assert package(directory, "audit")["unchanged"]
    return db


def projected_imports(directory):
    """Package a local proof using only a public dependency's narrower guarantee."""
    package(directory, "init", "example.base")
    package(directory, "init", "example.user")
    base, user = directory / "example.base", directory / "example.user"
    manifest = read(user / "package.json")
    manifest["dependencies"] = {"example.base": "*"}
    save(user / "package.json", manifest)
    public = read(base / "exports.json")["exports"]["identity"]
    source = read(base / "contracts.json")
    source_claim = source["changes"][0]["args"]
    graph = read(user / "graph.json")
    fn = graph["changes"][0]["args"]
    fn["payload"]["body"] = ["call", public, ["arg", 0]]
    save(user / "graph.json", graph)
    laws = read(user / "contracts.json")
    law = laws["changes"][0]["args"]["payload"]["contract"]
    law.update(
        requires=["ge", ["arg", 0], 0], ensures=["ge", ["result"], 0], assumptions=["$nonnegative"]
    )
    projection = {
        "subject": public,
        "projection": "graphc.guarantee/1",
        "contract": {**law, "assumptions": [source_claim["id"]]},
    }
    laws["changes"].insert(
        0,
        {
            "op": "graph.create",
            "args": {
                "id": "$nonnegative",
                "kind": "contract",
                "payload": projection,
            },
        },
    )
    save(user / "contracts.json", laws)
    first = package(directory, "build")
    assert first["obligations"] == 5 and first["checked"] == 2, first
    unchanged(package(directory, "audit"))
    consumer = directory / "consumer"
    run(directory, "init", consumer, "--template", "command")
    run(consumer, "add", "example.user", "--packages", first["sources"])
    assert run(consumer, "test", "--locked")["ok"]
    # Preserve the property in a stronger source. Recheck the implication
    # and reuse the downstream proof even though the release bytes change.
    statement = source_claim["payload"]["contract"]
    statement["ensures"] = ["and", statement["ensures"], ["le", ["result"], ["arg", 0]]]
    save(base / "contracts.json", source)
    stronger = package(directory, "build")
    fresh = package(directory, "test", "--no-cache")
    assert stronger["snapshot"] == fresh["snapshot"] != first["snapshot"]
    assert stronger["stats"]["test_executions"] == 0
    assert 0 < stronger["stats"]["solver_checks"] < fresh["stats"]["solver_checks"]
    before = (directory / "graphc.workspace.lock").read_bytes()
    statement["ensures"] = True
    save(base / "contracts.json", source)
    for flags in ([], ["--no-cache"]):
        failed = package(directory, "build", *flags, failed=True)
        assert failed["name"] == "example.user", failed
        assert any(row["status"] == "unknown" for row in failed["results"])
        assert before == (directory / "graphc.workspace.lock").read_bytes()


def paths_and_aliases(directory):
    root = directory / "project"
    package(directory, "init", "one", "--workspace", root)
    member = root / "one"
    # Resolve declarations across files without generating any persisted
    # reference table. A second clean directory must give the same graph.
    graph = read(member / "graph.json")
    first = graph["changes"][0]["args"]
    first["id"] = "$first"
    second = {**first, "id": "$second", "name": "one.second"}
    graph["changes"].append({"op": "graph.create", "args": second})
    first["payload"] = {
        **first["payload"],
        "body": ["block", ["return", ["call", "$second", ["arg", 0]]]],
    }
    save(member / "graph.json", graph)
    # Only export the caller. The private dependency remains tested.
    (member / "contracts.json").unlink()
    tests = read(member / "tests.json")
    example = tests["changes"][0]["args"]
    example.pop("id")
    example["subject"] = "$first"
    tests["changes"].append({"op": "graph.add_test", "args": {**example, "subject": "$second"}})
    save(member / "tests.json", tests)
    save(member / "exports.json", {"exports": {"identity": "$first"}})
    for path in (root, member):
        package(root, "build", "--build-dir", path, error="workspace")
        assert not (path / ".gitignore").exists() and not (path / "catalog").exists()
    output = directory / "generated"
    output.mkdir()
    (output / "notes").write_text("keep visible")
    fd = os.open(output, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        package(root, "build", "--build-dir", output, error="conflict")
    finally:
        os.close(fd)
    assert not (root / "graphc.workspace.lock").exists()
    first_build = package(root, "build", "--build-dir", output)
    assert first_build["checked"] == 2 and not (output / ".gitignore").exists()
    second_build = package(root, "build", "--locked")
    assert first_build["snapshot"] == second_build["snapshot"]
    assert first_build["lock_digest"] == second_build["lock_digest"]
    assert (root / ".graphc/workspace/.gitignore").read_text() == "*\n"
    # The same generated directory may have multiple spellings. Audit
    # accepts an ancestor alias, while a different directory with identical
    # artifact bytes cannot silently take over the selected catalog.
    alias = directory / "alias"
    alias.symlink_to(root, target_is_directory=True)
    through_alias = alias / ".graphc/workspace"
    via_alias = package(root, "build", "--locked", "--build-dir", through_alias)
    unchanged(via_alias)
    selected = root / ".graphc/workspace/sources.json"
    original = selected.read_bytes()
    config = read(selected)
    assert config["sources"][0]["directory"] == str((through_alias / "catalog").resolve())
    config["sources"][0]["directory"] = str(through_alias / "catalog")
    save(selected, config)
    accepted = package(root, "audit")
    unchanged(accepted)
    assert accepted["snapshot"] == first_build["snapshot"]
    package(root, "build", "--locked")
    assert selected.read_bytes() == original
    config["sources"][0]["directory"] = str(output / "catalog")
    save(selected, config)
    package(root, "audit", error="workspace")
    package(root, "build", "--locked", error="workspace")
    assert read(selected) == config
    selected.write_bytes(original)
    changed = read(member / "exports.json")
    changed["exports"]["identity"] = "$absent"
    save(member / "exports.json", changed)
    package(root, "test", error="reference")


def external(directory):
    supplier = directory / "supplier"
    consumer = directory / "consumer"
    supplier.mkdir()
    consumer.mkdir()
    package(supplier, "init", "math.plus", "--version", "1.0.0")
    package(supplier, "init", "math.minus", "--version", "1.0.0")
    built = package(supplier, "build")
    old_source = directory / "old.json"
    shutil.copyfile(built["sources"], old_source)
    package(consumer, "init", "sample")
    add = ("add", "math.plus@^1.0.0", "--packages", old_source)
    review = package(consumer, *add)
    package(consumer, *add, "--if-review", review["review"])
    other = ("add", "math.minus@^1.0.0", "--packages", old_source)
    plan = package(consumer, *other)
    selected = package(consumer, *other, "--if-review", plan["review"])
    for member in ("math.plus", "math.minus"):
        path = supplier / member / "package.json"
        save(path, {**read(path), "version": "1.1.0"})
    package(supplier, "build")
    sources = directory / "both.json"
    index = package(
        directory,
        "index",
        old_source.parent / "supplier" / ".graphc" / "workspace" / "catalog",
        "--config",
        sources,
    )
    assert index["count"] == 4
    inputs = ("--packages", sources)
    warm = package(consumer, "build", "--locked", *inputs)
    assert warm["lock_digest"] == selected["lock_digest"]
    unchanged(warm)
    assert len(package(consumer, "upgrade", *inputs)["changes"]) == 2
    proposal = package(consumer, "upgrade", "math.plus", *inputs)
    assert not proposal["written"]
    assert len(proposal["changes"]) == 1
    change = proposal["changes"][0]
    assert change["name"] == "math.plus"
    assert change["from"]["version"] == "1.0.0" and change["to"]["version"] == "1.1.0"
    package(
        consumer,
        "upgrade",
        "math.plus",
        "--packages",
        old_source,
        "--if-review",
        proposal["review"],
        error="conflict",
    )
    upgraded = package(consumer, "upgrade", "math.plus", *inputs, "--if-review", proposal["review"])
    assert upgraded["lock_digest"] == proposal["lock_digest"] != warm["lock_digest"]
    package(consumer, "build", "--packages", old_source, error="resolution")
    assert package(consumer, "audit", *inputs)["unchanged"]
    # A missing launcher catalog cannot be replaced by a workspace path.
    package(consumer, "test", error="resolution")


@contextlib.contextmanager
def working_directory(directory):
    previous = Path.cwd()
    try:
        os.chdir(directory)
        yield
    finally:
        os.chdir(previous)


def protocol(directory):
    config = directory / "graphc.workspace.json"
    with Client(mcp, None, "--project", directory, "--structured-only") as client:
        names = {tool["name"] for tool in client.rpc("tools/list", {})["tools"]}
        assert all(
            "graph.package_" + name in names
            for name in ("init", "build", "test", "preview", "audit", "add", "upgrade")
        )
        assert client.call("package_init", name="alpha", error=True)["error"] == "protected"
        assert not config.exists()
    with working_directory(directory), Client(mcp, None, allow, "--structured-only") as client:
        client.call("package_init", name="alpha")
        client.call("package_init", name="beta")
        assert client.call("package_preview", member="alpha")["checked"] == 1
        args = {"dependency": "beta", "member": "alpha", "range": "^0.1.0"}
        draft = client.call("package_add", **args)
        client.call("package_add", if_review=draft["review"], **args)
        draft = client.call("package_upgrade", **dict(args, range="0.1.0"))
        client.call("package_upgrade", if_review=draft["review"], **dict(args, range="0.1.0"))
        tested = client.call("package_test", member="alpha")
        assert tested["checked"] == 2
        alpha = next(row for row in tested["members"] if row["name"] == "alpha")
        assert alpha["mutation_testing"]["subjects"]
        skipped = client.call("package_test", member="alpha", mutation_testing=False)
        assert all("mutation_testing" not in row for row in skipped["members"])
        plan = client.call("package_preview")
        built = client.call("package_build", locked=True, if_review=plan["review"])
        audit = client.call("package_audit")
        assert audit["lock_digest"] == built["lock_digest"] == plan["lock_digest"]
        assert not (directory / ".graphc" / "graph.sqlite").exists()
        assert not client.call("packages")["installed"]
        assert client.call("package_build", path="/tmp", error=True)["error"] == "field"
        assert client.call("package_init", name="../elsewhere", error=True)["error"] == "manifest"
    with Client(mcp, ":memory:", allow) as client:
        assert client.call("package_test", error=True)["error"] == "workspace"
    with Client(mcp, None, "--project", directory, "--tools", "graph.package_test") as client:
        unchanged(client.call("package_test"))
    with Client(mcp, None, "--project", directory) as client:
        assert {item["manifest"]["name"] for item in client.call("package_catalog")["items"]} == {
            "alpha",
            "beta",
        }
    # A scoped test can skip unrelated members and the standard library.
    added = package(directory, "add", "std.time@^2.0.0", "--to", "alpha", "--include-lock")
    assert set(added["lock"]["packages"]) == {"alpha", "beta", "std.time", "std.math"}
    package(directory, "add", "std.time@^2.0.0", "--to", "alpha", "--if-review", added["review"])
    (directory / "alpha" / "graph.json").write_text("bad")
    restricted = package(directory, "test", "beta", "--include-lock")
    assert set(restricted["lock"]["packages"]) == {"beta"}
    assert restricted["stats"]["query_reused"] < 100


def adapters(directory):
    package(directory, "init", "example.native")
    name = "demo.zero"
    signature = {
        "params": [],
        "result": "string",
        "buffers": {"inputs": [], "result": 64, "lifetime": "call"},
    }
    caps = {name: signature}
    target = run(directory, "version")["target"]
    contract = {
        "abi": "graphc.native/2",
        "library": "buffers",
        "version": "2",
        "targets": [target],
        "assumptions": ["Trust this test adapter."],
        "operations": {name: {"interface": signature, "ownership": "value", "effects": []}},
    }
    member = directory / "example.native"
    manifest = read(member / "package.json")
    save(member / "package.json", dict(manifest, format="graphc.package/2", native=contract))
    graph = read(member / "graph.json")
    fn = graph["changes"][0]["args"]
    fn["payload"] = {
        "effects": "infer",
        "interface": {"params": [], "result": "string"},
        "capabilities": caps,
        "body": ["external", name],
    }
    save(member / "graph.json", graph)
    (member / "contracts.json").unlink()
    replay = {
        "format": "graphc.replay/2",
        "capabilities": caps,
        "calls": [{"case": 0, "name": name, "args": [], "result": ""}],
    }
    tests = read(member / "tests.json")
    tests["changes"][0]["args"].update(args=[], expected="", replay=replay)
    save(member / "tests.json", tests)
    source = member / "adapter.c"
    raw = Path(__file__).with_name("native_buffers.c").read_bytes()
    source.write_bytes(raw)
    digest = hashlib.sha256(raw).hexdigest()
    recipe = {
        "format": "graphc.adapter/1",
        "id": "buffers",
        "source": "adapter.c",
        "language": "c11",
        "libraries": [],
        "sha256": digest,
    }
    save(member / "adapter.json", dict(recipe, flags=["-O2"]))
    package(directory, "preview", error="adapter")
    save(member / "adapter.json", recipe)
    reviewed = package(directory, "preview")
    assert reviewed["adapters"] == {"example.native": recipe}
    assert reviewed["trust"]["example.native"]["abi"] == "graphc.native/2"
    source.write_bytes(raw + b"\n")
    package(directory, "build", "--if-review", reviewed["review"], error="adapter_digest")
    source.write_bytes(raw)
    built = package(directory, "build", "--if-review", reviewed["review"])
    assert built["stats"]["external_calls"] == 0 and not list(directory.rglob("*.o"))
    # Native source is a reviewed build input. Changing its pin should
    # invalidate a review while preserving evidence for the same graph.
    before = package(directory, "preview")
    changed = raw + b"\n"
    source.write_bytes(changed)
    save(member / "adapter.json", dict(recipe, sha256=hashlib.sha256(changed).hexdigest()))
    package(directory, "build", "--if-review", before["review"], error="conflict")
    warm = package(directory, "audit")
    fresh = package(directory, "test", "--no-cache")
    unchanged(warm)
    assert warm["lock_digest"] == fresh["lock_digest"] == before["lock_digest"]
    assert warm["snapshot"] == fresh["snapshot"] == before["snapshot"]
    assert not warm["stats"]["external_replayed"]
    # One replay for the member and another for the combined graph.
    assert fresh["stats"]["external_replayed"] == fresh["stats"]["test_executions"] == 2
    assert not fresh["stats"]["external_calls"] and not fresh["stats"]["query_reused"]
    source.write_bytes(raw)
    save(member / "adapter.json", recipe)
    obj = directory / "adapter.o"
    command = ("adapter", "example.native", "--out", obj)
    package(directory, *command, "--if-source", "0" * 64, error="conflict")
    assert not obj.exists()
    save(member / "adapter.json", dict(recipe, id="absent"))
    missing = package(directory, *command, error="object")
    assert "graphc_native_2_absent" in missing["message"] and not obj.exists()
    save(member / "adapter.json", recipe)
    compiled = package(directory, *command, "--if-source", digest)
    assert hashlib.sha256(obj.read_bytes()).hexdigest() == compiled["sha256"]
    package(directory, *command, error="file")
    db = directory / "project.sqlite"
    package(
        directory,
        "install",
        db,
        "--packages",
        built["sources"],
        "--locked",
        directory / "graphc.workspace.lock",
        allow,
    )
    binding = dict(
        compiled, package="example.native", digest=built["members"][0]["digest"], grants={name: 1}
    )
    links = directory / "links.json"
    save(
        links,
        {
            "format": "graphc.native-links/2",
            "target": target,
            "bindings": {"buffers": binding},
            "max_resources": 0,
            "transport": None,
        },
    )
    exe = directory / "linked"
    run(directory, "build", db, "--root", fn["id"], "--native", links, "--exe", exe)
    denied = subprocess.run([exe], capture_output=True, check=False, timeout=10)
    assert denied.returncode and json.loads(denied.stderr)["error"] == "capability_denied"
    tape = directory / "native.json"
    live = subprocess.run(
        [exe, "--grant", name, "--record", tape], capture_output=True, check=True, timeout=10
    )
    assert json.loads(live.stdout) == "" and read(tape) == replay
    replayed = run(directory, "run", db, "--root", fn["id"], "--replay", tape)
    assert replayed["stats"]["external_replayed"] == 1 and replayed["stats"]["external_calls"] == 0

    # A locked application can call the package, but neither a test nor
    # package-provided metadata can authorize a live binding.
    app = directory / "tool"
    run(directory, "init", app, "--template", "command")
    run(app, "add", "example.native", "--packages", built["sources"])
    descriptor = read(app / "graphc.app.json")
    descriptor["imports"] = {"zero": ["example.native", "identity"]}
    save(app / "graphc.app.json", descriptor)
    graph = read(app / "graph.json")
    graph["changes"][0]["args"]["payload"] = {
        "effects": "infer",
        "interface": {"params": [], "result": "string"},
        "body": ["block", ["return", ["call", "$zero"]]],
    }
    save(app / "graph.json", graph)
    tests = read(app / "tests.json")
    tests["changes"][0]["args"].update(expected="", replay=replay)
    save(app / "tests.json", tests)
    run(app, "build", "--locked", error="native_links")
    assert run(app, "run", "--replay", tape)["result"] == ""
    approval = app / "adapters.json"
    binding = {"sha256": "0" * 64, "libraries": [], "grants": {name: 1}}
    config = {
        "format": "graphc.adapters/1",
        "workspace": "..",
        "bindings": {"example.native": binding},
        "max_resources": 0,
        "transport": None,
    }
    save(approval, config)
    run(app, "build", "--adapters", approval, error="conflict")
    binding["sha256"] = digest
    save(approval, config)
    linked = run(app, "build", "--locked", "--adapters", approval)
    libraries = directory / "system-libraries"
    relocated = directory / "relocated-libraries"
    libraries.mkdir()
    relocated.mkdir()
    first = run(
        app, "build", "--reproducible", "--adapters", approval, "--library-dir", libraries
    )
    receipt = read(Path(first["build_receipt"]))
    assert receipt["link"]["adapters"] == [compiled["sha256"]]
    verified = run(
        app, "build", "--verify-build", first["build_receipt"],
        "--adapters", approval, "--library-dir", relocated,
    )
    assert verified["native"]["digest"] != first["native"]["digest"]
    assert verified["reproduction_verified"]
    assert verified["build_digest"] == first["build_digest"]
    assert verified["executable"] == first["executable"] == linked["executable"]
    assert not verified["stats"]["query_reused"]
    denied = subprocess.run([linked["binary"]], capture_output=True, check=False, timeout=10)
    assert denied.returncode and json.loads(denied.stderr)["error"] == "capability_denied"
    captured = app / "recording.json"
    assert (
        run(app, "run", "--adapters", approval, "--", "--grant", name, "--record", captured) == ""
    )
    assert read(captured) == replay
    with Client(mcp, None, "--project", app, allow, "--structured-only") as agent:
        assert agent.call("app_build", error=True)["error"] == "native_links"
        assert agent.call("app_build", adapters=str(approval), error=True)["error"] == "field"
    with Client(mcp, None, "--project", app, allow, "--app-native", links) as agent:
        approved = agent.call("app_build", locked=True)
        assert approved["native"] == linked["native"]
        replayed = agent.call("app_run", replay=replay)
        assert replayed["result"] == "" and replayed["stats"]["external_calls"] == 0
        assert agent.call("app_run", grant=name, error=True)["error"] == "field"

    updated = dict(manifest, format="graphc.package/4", native=contract, version="0.2.0")
    save(member / "package.json", updated)
    package(directory, "preview", error="manifest")
    contract["options"] = [{"name": "setting", "kind": "environment"}]
    save(member / "package.json", dict(updated, format="graphc.package/2"))
    package(directory, "preview", error="manifest")
    save(member / "package.json", updated)
    changed = package(directory, "preview")
    assert changed["changes"][0]["trust_changed"]
    new = package(directory, "build", "--if-review", changed["review"])
    assert new["lock_digest"] != built["lock_digest"]
    assert new["trust"]["example.native"]["options"] == contract["options"]
    fresh = package(directory, "test", "--no-cache")
    assert fresh["snapshot"] == new["snapshot"] and not fresh["stats"]["query_reused"]
    unchanged(package(directory, "audit"))
    restored = directory / "restored"
    restored.mkdir()
    for path in ("package.json", "graph.json", "graphc.app.json", "tests.json"):
        shutil.copyfile(app / path, restored / path)
    run(restored, "install", "--packages", new["sources"])
    selected = run(restored, "build", "--locked", "--adapters", approval)
    assert selected["native"]["format"] == "graphc.native-resolution/3"
    assert selected["native"]["digest"] != linked["native"]["digest"]
    assert selected["artifact"] == linked["artifact"]
    # A new option declaration cannot replace the old app's pinned provider.
    run(app, "build", "--locked", "--adapters", approval, error="adapter")
    assert run(app, "run", "--replay", tape)["result"] == ""

    # A wrapper forwards an installed operation. It cannot turn itself into
    # an adapter, even if it directly declares an identical operation.
    package(directory, "init", "example.forward")
    wrapper = directory / "example.forward"
    forward = dict(
        read(wrapper / "package.json"),
        format="graphc.package/5",
        native_dependency="example.native",
    )
    save(wrapper / "package.json", forward)
    package(directory, "preview", error="manifest")
    forward["dependencies"] = {"example.native": "0.2.0"}
    save(wrapper / "package.json", forward)
    package(directory, "preview", error="native_contract")
    (wrapper / "contracts.json").unlink()
    wrap_graph = read(wrapper / "graph.json")
    wrap = wrap_graph["changes"][0]["args"]
    wrap["payload"] = fn["payload"]
    save(wrapper / "graph.json", wrap_graph)
    cases = read(wrapper / "tests.json")
    cases["changes"][0]["args"].update(args=[], expected="", replay=replay)
    save(wrapper / "tests.json", cases)
    package(directory, "preview", error="native_contract")
    wrap["payload"] = {
        "interface": {"params": [], "result": "string"},
        "effects": "infer",
        "body": ["block", ["return", ["call", fn["id"]]]],
    }
    save(wrapper / "graph.json", wrap_graph)
    exports = read(wrapper / "exports.json")
    entry = {"target": wrap["id"], "semantic": {"external": dict(contract, version="9")}}
    save(wrapper / "exports.json", {"exports": {"identity": entry}})
    package(directory, "preview", error="native_contract")
    save(wrapper / "exports.json", exports)
    proposal = package(directory, "preview")
    assert proposal["trust"]["example.forward"] == {"native_dependency": "example.native"}
    solution = package(directory, "build", "--if-review", proposal["review"])
    unchanged(package(directory, "audit"))
    consumer = directory / "consumer"
    run(directory, "init", consumer, "--template", "command")
    run(consumer, "add", "example.forward", "--packages", solution["sources"])
    descriptor["imports"]["zero"][0] = "example.forward"
    save(consumer / "graphc.app.json", descriptor)
    for path in ("graph.json", "tests.json"):
        shutil.copyfile(app / path, consumer / path)
    ret = run(consumer, "build", "--locked", "--adapters", approval)
    assert ret["operations"] == caps
    assert ret["native"]["bindings"]["buffers"]["package"] == "example.native"
    assert run(consumer, "run", "--replay", tape)["result"] == ""
    result = subprocess.run(
        [ret["binary"], "--grant", name, "--option", "setting", "APP"],
        check=True,
        capture_output=True,
        timeout=10,
    )
    assert json.loads(result.stdout) == ""


if __name__ == "__main__":
    for case in (local, projected_imports, paths_and_aliases, external, protocol, adapters):
        with tempfile.TemporaryDirectory() as work:
            case(Path(work))
