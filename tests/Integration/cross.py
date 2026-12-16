"""Exchange a signed cross-build, then link and exercise the objects on their target."""

import argparse
import filecmp
import json
import subprocess
import tempfile
from pathlib import Path

from native_program import native

examples = Path(__file__).resolve().parents[2] / "examples"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("role", choices=["produce", "consume"])
parser.add_argument("cli", type=Path)
parser.add_argument("directory", type=Path)
parser.add_argument("--target", required=True)
parser.add_argument("--trust")
parser.add_argument("--manifest")
parser.add_argument("--archive")
parser.add_argument("--artifact")
args = parser.parse_args()
archive, cache = args.directory / "program.gcs", args.directory / "cas"
policy = ["--policy-file", examples / "release-policy.json", "-O2"]


def run(*words, payload=""):
    proc = subprocess.run(
        [args.cli, *words], check=False, input=payload, text=True, capture_output=True, timeout=90
    )
    assert proc.returncode == 0 and not proc.stderr, (words, proc.stdout[:900], proc.stderr[:900])
    return json.loads(proc.stdout)


def produce(db, key):
    program = json.loads((examples / "release.json").read_text())
    program["changes"] += json.loads((examples / "release-api.json").read_text())["changes"]
    source = run("apply", db, "--allow-spec-changes", *policy, payload=json.dumps(program))
    assert source["ok"] and source["stats"]["test_executions"] == 2
    selection = ["--target", args.target, "--snapshot", str(source["committed"]), "-O2"]
    args.directory.mkdir(parents=True)
    compiled = run("build", db, *selection, "--library", args.directory / "library")
    assert compiled["target"] == args.target and compiled["stats"]["compilation_executions"] == 2
    assert compiled["stats"]["test_executions"] == 0
    graph = run("snapshot", "export", db, archive, "--snapshot", str(source["committed"]))
    worker = run("cache", "keygen", key)["worker"]
    signed = run("cache", "export", db, cache, "--sign", key, *selection)
    assert signed["snapshot"] == compiled["snapshot"] == graph["snapshot"]
    assert signed["worker"] == worker and signed["target"] == args.target
    assert signed["records"] == 11  # 2 x 4 compiler queries, two contracts and the module
    print("worker=" + worker)
    print("manifest=" + signed["manifest"])
    print("archive=" + graph["archive"])
    print("artifact=" + compiled["artifact"])


def consume(db, root):
    receipt = run("cache", "import", db, cache, args.manifest, "--trust", args.trust)
    assert receipt["inserted"] == 11
    report = run(
        "snapshot",
        "import",
        db,
        archive,
        "--expect",
        args.archive,
        "--allow-spec-changes",
        *policy,
        "--verbose",
    )
    assert report["ok"] and report["snapshot"] == receipt["source_snapshot"]
    stats = report["stats"]
    # The target retrieves the actual foreign-built objects. Run both tests
    # and independently reproduce both objects under the consumer policy.
    assert stats["queries"]["compile"]["executed"] == 0
    assert stats["queries"]["compile"]["reused"] == 2
    assert stats["test_executions"] == stats["jit_links"] == 2
    assert stats["reproduction_compilations"] == stats["compilation_executions"] == 2
    directory = root / "imported"
    built = run("build", db, *policy, "--out", directory)
    assert built["artifact"] == args.artifact and built["stats"]["query_executions"] == 0
    fresh = root / "fresh"
    rebuilt = run("build", db, "-O2", "--out", fresh, "--no-cache")
    assert rebuilt["artifact"] == args.artifact and rebuilt["stats"]["compilation_executions"] == 2
    assert {p.name: p.read_bytes() for p in directory.iterdir()} == {
        p.name: p.read_bytes() for p in fresh.iterdir()
    }
    header, *rows = map(json.loads, (directory / "manifest.jsonl").read_text().splitlines())
    assert header["target"]["triple"] == args.target
    for row in rows:
        observation = run(
            "call", db, "graph.explain", "-O2", "--args", json.dumps({"id": row["id"]})
        )
        assert observation["worker"] == args.trust and observation["output"] == row["object"]

    # Compare every byte, including the linker's symbol index and manifest.
    # Only link the package that the consumer created from verified objects.
    package = root / "consumer-library"
    library = run("build", db, *policy, "--library", package)
    assert library["artifact"] == args.artifact and library["stats"]["query_executions"] == 0
    for path in package.iterdir():
        assert filecmp.cmp(path, args.directory / "library" / path.name, shallow=False), path.name

    # Exercise the generated C header and a call across the two objects.
    (package / "main.c").write_text(
        '#include "graphc.h"\n'
        "int main(void) { return graphc_export_inc(41) != 42 || graphc_export_twice(40) != 42; }\n"
    )
    exe = root / "client"
    subprocess.run(
        [
            "/usr/bin/cc",
            "-std=c11",
            "main.c",
            "graphc_guards.c",
            "libgraphc.a",
            "-o",
            exe,
        ],
        cwd=package,
        check=True,
        timeout=60,
    )
    native(exe)
    result = run("run", db, *policy, "--", "40")
    assert result["result"] == 42 and result["stats"]["compilation_executions"] == 0
    print(
        json.dumps(
            {
                "target": args.target,
                "artifact": built["artifact"],
                "imported_objects": 2,
                "static_library": library["archive_digest"],
                "tests": stats["test_executions"],
                "reproductions": stats["reproduction_compilations"],
                "identical_to_fresh": True,
                "c_client": "passed",
                "worker": result["result"],
            }
        )
    )


host = run("version")["target"]
with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    db = root / "worker.sqlite"
    if args.role == "produce":
        if args.target == host:
            parser.error("select a different target from the producer")
        produce(db, root / "sign.gckey")
    else:
        if args.target != host:
            parser.error("consumer must run on the selected target")
        if not all([args.trust, args.manifest, args.archive, args.artifact]):
            parser.error("consumer requires all four pins from a trusted source")
        consume(db, root)
