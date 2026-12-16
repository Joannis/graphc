"""Verify signed component closure, composition and a second binary application."""

import argparse
import base64
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
import base64_filter as seed
import components as app
from agent import Client, function


def run(cli, *args, data=b"", status=0):
    response = subprocess.run(
        [cli, *args], input=data, capture_output=True, timeout=90, check=False
    )
    assert response.returncode == status, (
        response.args,
        response.returncode,
        response.stdout[:400],
        response.stderr[:400],
    )
    assert not (response.stdout if status == 1 else response.stderr)
    return response.stderr if status == 1 else response.stdout


def check_imports(binary, root, pins):
    def command(*args, status=0):
        return json.loads(run(binary / "graphc", *args, status=status))

    archive = root / "group.gcs"
    src = root / "producer.sqlite"
    db = root / "consumer.sqlite"
    destination = root / "new.sqlite"
    complete = root / "all.gcs"
    group = ["--module", app.LIBRARY]
    source = command("snapshot", "export", src, complete)
    selected = command(
        "snapshot", "export", src, root / "same.gcs", *group, "--snapshot", str(source["commit"])
    )
    assert selected["archive"] == pins["archive"]
    assert selected["source_snapshot"] == source["snapshot"] != pins["component"]
    assert selected["nodes"] == 8 and source["nodes"] == 18
    assert (root / "same.gcs").read_bytes() == archive.read_bytes()
    # The unwrapped main and all its own integration cases stay in the producer.
    raw = archive.read_bytes()
    assert seed.MAIN.encode() not in raw and b"Zm9vYmFy" not in raw
    for extra in [["--module"], [*group, *group], ["--module", seed.MAIN]]:
        command("snapshot", "export", src, root / "blocked", *extra, status=1)
    assert not (root / "blocked").exists()
    assert (
        command("snapshot", "import", destination, complete, app.SPEC, "--compose", status=1)[
            "error"
        ]
        == "component"
    )
    merge = ["snapshot", "import", destination, archive, "--compose"]
    assert command(*merge, "--expect", "0" * 64, app.SPEC, status=1)["error"] == "archive_digest"
    assert command(*merge, status=1)["error"] == "protected"
    # The component has unit coverage, but its source application's
    # integration tests do not discharge this narrower release policy.
    gated = command(*merge, app.SPEC, "--policy", "release", *seed.SOLVER, status=2)
    assert gated["diagnostics"][0]["error"] == "missing_integration"
    assert command("call", destination, "graph.search")["total"] == 0
    assert (
        command("verify", src, *group, "--policy", "release", *seed.SOLVER, status=2)["snapshot"]
        == pins["component"]
    )
    report = command("verify", src, *group, "--policy", "critical", "-O2", *seed.SOLVER)
    assert report["stats"]["query_executions"] == 0 and report["checked"] == 2
    run(binary / "graphc", "build", src, *group, "--root", seed.MAIN, status=1)
    previous = command("build", src, *group, "-O2")
    reused = command("build", db, *group, "-O2")
    fresh = command("build", db, *group, "-O2", "--no-cache")
    assert previous["artifact"] == reused["artifact"] == fresh["artifact"]
    assert (
        reused["stats"]["query_executions"] == 0 and fresh["stats"]["compilation_executions"] == 2
    )
    assert reused["snapshot"] == pins["component"] and reused["module"] == app.LIBRARY
    assert (
        run(
            binary / "graphc",
            "run",
            db,
            *group,
            "--entry",
            "encode_group",
            "--stdin",
            "--stdout",
            "--",
            "0",
            data=b"abc",
        )
        == b"YWJj"
    )
    assert (
        json.loads(run(binary / "graphc", "run", db, *group, status=1))["error"] == "missing_entry"
    )
    # Reimporting with unchanged revisions preserves local display metadata.
    with Client(binary / "graph-mcp", db, *app.OPTIONS) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=seed.GROUP, name="local_group")
        published = call("commit", tx=tx)
    again = command("snapshot", "import", db, archive, "--compose", app.SPEC, "-O2", *seed.SOLVER)
    assert again["stats"]["query_executions"] == 0
    assert again["added"] == 0 and again["metadata_preserved"] == 1 and again["shared"] == 8
    assert again["snapshot"] == published["snapshot"]
    with Client(binary / "graph-mcp", db, *app.OPTIONS) as client:
        call = client.call
        assert call("query", id=seed.GROUP)["name"] == "local_group"
        assert call("search", text=seed.MAIN)["total"] == 0
        assert call("explain", id=seed.GROUP)["origin"] == "worker"
        assert call("explain", id=app.MAIN)["origin"] == "local"
        first = call("component", module=app.LIBRARY, kind="function", limit=1)
        second = call("component", module=app.LIBRARY, kind="function", offset=first["next"])
        assert [row["id"] for row in first["items"] + second["items"]] == [seed.DIGIT, seed.GROUP]
        assert first["component"] == pins["component"]
        assert call("verify", id=seed.GROUP, module=app.LIBRARY, error=True)["error"] == "field"
        assert (
            call("verify", module=app.LIBRARY, policy="critical")["stats"]["query_executions"] == 0
        )
        assert call("verify", policy="release")["stats"]["query_executions"] == 0
    # A UUID collision may neither redirect a dependency nor partly install.
    with Client(binary / "graph-mcp", destination) as client:
        call = client.call
        tx = call("begin")["tx"]
        call("create", tx=tx, id=seed.GROUP, kind="function", payload=function(0))
        saved = call("commit", tx=tx)
    conflict = command(*merge, app.SPEC, status=1)
    assert conflict["error"] == "conflict" and conflict["node"] == seed.GROUP
    assert command("verify", destination)["snapshot"] == saved["snapshot"]
    # Independent UUIDs can still conflict at the public name boundary.
    collision = root / "names.sqlite"
    with Client(binary / "graph-mcp", collision, app.SPEC) as client:
        call = client.call
        tx = call("begin")["tx"]
        call("create", tx=tx, id=app.MAIN, kind="function", payload=function(0))
        app.export(call, tx, app.APP, "encode_group", app.MAIN)
        saved = call("commit", tx=tx)
    denied = command("snapshot", "import", collision, archive, "--compose", app.SPEC, status=2)
    assert denied["diagnostics"][0]["error"] == "ambiguous_entry"
    assert command("verify", collision)["snapshot"] == saved["snapshot"]


def check_outputs(binary, root, extended):
    db = root / "consumer.sqlite"
    cli = binary / "graphc"
    executable = root / "wrapped"
    report = json.loads(
        run(cli, "build", db, "-O2", *seed.SOLVER, "--policy", "release", "--exe", executable)
    )
    assert report["stats"]["query_executions"] == 0 and report["entry"] == app.MAIN
    sizes = [0, 1, 2, 3, 55, 56, 57, 58, 59, 112, 113, 114, 115, 4096, 65537]
    if extended:
        sizes.extend([app.MAX_INPUT - 1, app.MAX_INPUT])
    # The worker budget includes startup, object linking and the complete byte transfer.
    invoke = [cli, "run", db, "-O2", "--stdin", "--stdout", "--timeout-ms", "20000"]
    rng = random.Random(7411)
    for n in sizes:
        data = rng.randbytes(n)
        expected = base64.encodebytes(data).replace(b"\n", b"\r\n")
        actual = run(*invoke, data=data)
        assert actual == expected and native(executable, data=data, raw=True) == expected, n
    if extended:
        too_large = bytes(app.MAX_INPUT + 1)
        problem = json.loads(run(*invoke, data=too_large, status=1))
        assert problem["error"] == "assertion" and problem["node"] == app.MAIN
        assert json.loads(native(executable, data=too_large, status=2))["error"] == "assertion"
    return len(sizes) * 2


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        result = app.demo(args.bin, root)
        library = result["library"]
        assert library["records"] == 16 and result["added"] == 8 and result["import_queries"] == 0
        assert library["counts"] == {
            "contract": 2,
            "function": 2,
            "module": 1,
            "proof": 1,
            "test": 2,
        }
        application = result["application"]
        assert application["compiled"] == [app.MAIN] and application["checks"] == 14
        assert application["sample"] == "R3JhcGhD\r\n" and application["warm_queries"] == 0
        check_imports(args.bin, root, library)
        comparisons = check_outputs(args.bin, root, args.extended)
        print(
            json.dumps(
                {
                    "component": library["component"],
                    "archive": library["archive"],
                    "comparisons": comparisons,
                }
            )
        )


if __name__ == "__main__":
    main()
