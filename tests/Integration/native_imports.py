"""Check actual imports before exposing an adapter object or linked executable."""

import argparse
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import sys
import tempfile

from native_bindings import Client, kv, program, run, save
from transport import install


def compile_member(root, cli, sanitize):
    """Compile the reviewed SQLite source against a local workspace manifest."""
    root.mkdir()
    name = kv.MANIFEST["name"]
    run(root, cli, "package", "init", name)
    member = root / name
    graph = kv.package_graph()["changes"]
    functions = [c for c in graph if c["args"].get("kind") == "function"]
    tests = [c for c in graph if c["op"] == "graph.add_test"]
    exports = {k.split(".")[1]: kv.identity(k) for k in kv.CAPS}
    save(member / "graph.json", {"changes": functions})
    save(member / "tests.json", {"changes": tests})
    save(member / "exports.json", {"exports": exports})
    save(member / "contracts.json", {"changes": []})
    source = (kv.HERE / "adapter.c").read_bytes()
    (member / "adapter.c").write_bytes(source)
    recipe = {
        "format": "graphc.adapter/1",
        "id": "kv",
        "source": "adapter.c",
        "language": "c11",
        "libraries": ["sqlite3"],
        "sha256": hashlib.sha256(source).hexdigest(),
    }
    save(member / "adapter.json", recipe)
    reviewed = deepcopy(kv.MANIFEST)
    operation = reviewed["native"]["operations"]["sqlite.get"]
    operation["wrapper"]["calls"].remove("sqlite3_column_type")
    manifest = save(member / "package.json", reviewed)
    output = root / "adapter.o"
    command = [cli, "package", "adapter", name, "--out", output, "--if-source", recipe["sha256"]]
    failed = run(root, *command, error="native_import")
    assert "sqlite3_column_type" in failed["message"] and not output.exists()
    save(manifest, kv.MANIFEST)

    # Force exact undefined symbols independently of the compiler's optimizer.
    # These probes are inspected as relocatable objects, never linked or run.
    def probe(symbol, code, accepted=False):
        changed = source + b"\n" + code.replace("SYMBOL", symbol).encode()
        (member / "adapter.c").write_bytes(changed)
        digest = hashlib.sha256(changed).hexdigest()
        save(member / "adapter.json", {**recipe, "sha256": digest})
        if accepted:
            result = run(root, *command[:-1], digest)
            assert result["sha256"] == hashlib.sha256(output.read_bytes()).hexdigest()
            output.unlink()
        else:
            failed = run(root, *command[:-1], digest, error="native_import")
            assert symbol in failed["message"] and not output.exists()

    # GCC can lower a declared poll to glibc's buffer-checked entry point.
    poll = """
#include <poll.h>
extern int SYMBOL(struct pollfd *, nfds_t, int, size_t);
int probe(struct pollfd *p) { return SYMBOL(p, 1, 0, sizeof(*p)); }
"""
    probe("__poll_chk", poll)
    declared = deepcopy(kv.MANIFEST)
    calls = declared["native"]["operations"]["sqlite.open"]["wrapper"]["calls"]
    calls.append("poll")
    calls.sort()
    save(manifest, declared)
    probe("__poll_chk", poll, accepted=sys.platform != "darwin")
    probe("__poll_chk_extra", poll)
    save(manifest, kv.MANIFEST)

    # Sanitized builds insert calls to the sanitizer runtimes. Only the
    # compiler's recognized helpers can be implicit, including report widths.
    poison = """
extern void SYMBOL(void *, size_t);
void probe(char *p) { SYMBOL(p, 1); }
"""
    probe("__asan_poison_stack_memory", poison, accepted=sanitize and sys.platform != "darwin")
    probe("__asan_poison_stack_memory_extra", poison)
    for symbol in ("__asan_report_load42", "__ubsan_handle_unlisted"):
        probe(symbol, "extern int SYMBOL(void);\nint probe(void) { return SYMBOL(); }\n")
    (member / "adapter.c").write_bytes(source)
    save(member / "adapter.json", recipe)
    approved = run(root, *command)
    assert approved["sha256"] == hashlib.sha256(output.read_bytes()).hexdigest()

    # A wrapper must not hide a failed release even when the recorded
    # fixture only exercises a successful close.
    close = next(c["args"]["payload"] for c in functions
                 if c["args"]["id"] == kv.identity("sqlite.close"))
    close["body"] = ["let", close["body"], True]
    save(member / "graph.json", {"changes": functions})
    for cache in ([], ["--no-cache"]):
        with Client(cli.with_name("graph-mcp"), None, "--project", root, *cache) as agent:
            failure = agent.call("package_preview", error=True)
            assert failure["error"] == "native_wrapper", failure
            assert "sqlite.close" in failure["message"], failure


def rejected(root, command, symbol):
    for suffix, flags in (("warm", []), ("fresh", ["--no-cache"])):
        output = root / ("rejected-" + suffix)
        failure = run(root, *command, *flags, "--exe", output, error="native_import")
        assert symbol in failure["message"] and "wrapper.calls" in failure["message"]
        assert not output.exists()


def native(root, cli, cc):
    baseline = kv.build(cli, cc, root)
    links = json.loads((root / "links.json").read_text())
    source = (kv.HERE / "adapter.c").read_text()
    # A new library call changes the object, even though its provider
    # symbol, ABI, grants and every graph node still match.
    changed = source.replace(
        "sqlite3_libversion_number() / 1000000 != 3",
        "sqlite3_libversion_number() / 1000000 != 3 || !sqlite3_threadsafe()",
    )
    assert changed != source
    path = root / "changed.c"
    path.write_text(changed)
    binding = links["bindings"]["kv"]
    binding.update(kv.adapter(cc, path, root / "changed.o"))
    altered = save(root / "changed.json", links)
    options = [cli, "build", root / "app.sqlite", "--policy", "tested", "--native"]
    rejected(root, [*options, altered], "sqlite3_threadsafe")
    # The previously checked object remains usable with its original receipt.
    exe = root / "approved"
    ok = run(root, *options, root / "links.json", "--exe", exe)
    assert ok["native"] == baseline["native"] and ok["artifact"] == baseline["artifact"]
    assert not ok["stats"]["test_executions"] and not ok["stats"]["compilation_executions"]
    assert program(exe, *kv.GRANTS, "0") == {"ok": 0}


def transport(root, tools, cc):
    root.mkdir()
    cli = tools / "graphc"
    # Match the existing test-only stream. Its log helper aborts on a
    # failed write, and errno commonly imports an OS-specific accessor.
    log = ["abort", "fflush", "fputc"]
    read = ["errno", "recv"]

    def callback(calls, failure):
        return {"calls": sorted(calls), "failure": failure}

    wrappers = {
        "format": "graphc.transport-wrappers/1",
        "callbacks": {
            "configure": callback(log + ["graphc_native_option", "fopen"], "Null on open error."),
            "destroy": callback(log + ["fclose"], "Abort on log failure."),
            "open_peer": callback(log + ["calloc"], "Null on allocation failure."),
            "handshake": callback(read, "Forward read errors to the launcher."),
            "receive": callback(log + read, "Return the read status or abort on log failure."),
            "transmit": callback(log + read + ["send"], "Return GCTR_ERROR on send failure."),
            "pending": callback([], "Read local counters only."),
            "shutdown_peer": callback(log, "Abort on log failure."),
            "close_peer": callback(log + ["free"], "Abort on log failure."),
        },
    }
    app, release = install(root, tools, wrappers=wrappers)
    source = Path(__file__).with_name("transport.c").read_text()
    path = root / "transport.c"
    path.write_text(source)
    binding = {
        **kv.adapter(cc, path, root / "transport.o"),
        "package": "example.stream",
        "digest": release["digest"],
        "libraries": [],
        "library_dirs": [],
    }
    config = {
        "format": "graphc.native-links/2",
        "target": run(root, cli, "version")["target"],
        "max_resources": 0,
        "bindings": {},
        "transport": binding,
    }
    links = save(root / "links.json", config)
    command = [cli, "build", app, "--service", "--policy", "tested", "--native", links]
    approved = run(root, *command, "--exe", root / "stream")
    assert approved["native"]["transport"]["contract"]["wrappers"] == wrappers
    changed = source.replace("if (!path ||", "if (getpid() <= 0 || !path ||")
    assert changed != source
    path.write_text("#include <unistd.h>\n" + changed)
    binding.update(kv.adapter(cc, path, root / "changed.o"))
    save(links, config)
    rejected(root, command, "getpid")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    tools = args.bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        compile_member(root / "workspace", tools / "graphc", args.sanitize)
        native(root / "native", tools / "graphc", args.cc)
        transport(root / "stream", tools, args.cc)
