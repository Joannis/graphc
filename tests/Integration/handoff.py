"""Run one half of a compatible-worker test. The consumer needs no authoring fixture."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("role", choices=["produce", "consume"])
parser.add_argument("cli", type=Path)
parser.add_argument("directory", type=Path)
parser.add_argument("--trust")
parser.add_argument("--manifest")
parser.add_argument("--archive")
args = parser.parse_args()
archive = args.directory / "program.gcs"
objects = args.directory / "cas"


def run(*words, payload=""):
    return json.loads(subprocess.run([args.cli, *words], input=payload, text=True,
                                     check=True, stdout=subprocess.PIPE, timeout=30).stdout)


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "worker.sqlite"
    if args.role == "produce":
        fixture = (Path(__file__).parents[2] / "examples/release.json").read_text()
        key = Path(work) / "sign.gckey"
        worker = run("cache", "keygen", key)["worker"]
        cold = run("apply", db, "--policy", "release", payload=fixture)
        assert cold["ok"] and cold["stats"]["test_executions"] == 2
        assert cold["staging_stats"]["verification_executions"] == 2
        assert cold["stats"]["reproduction_compilations"] == 2
        args.directory.mkdir(parents=True, exist_ok=True)
        selection = ["--snapshot", str(cold["committed"])]
        graph = run("snapshot", "export", db, archive, *selection)
        bundle = run("cache", "export", db, objects, "--sign", key, *selection,
                     "--policy", "release")
        assert bundle["verified_policy"] == "release" and bundle["stats"]["query_executions"] == 0
        assert bundle["commit"] == graph["commit"] == cold["committed"]
        assert bundle["worker"] == worker and bundle["records"] == 14
        assert bundle["snapshot"] == graph["snapshot"]
        print("worker=" + worker)
        print("manifest=" + bundle["manifest"])
        print("archive=" + graph["archive"])
    else:
        if not args.trust or not args.manifest or not args.archive:
            parser.error("consume requires --trust, --manifest and --archive")
        receipt = run("cache", "import", db, objects, args.manifest, "--trust", args.trust)
        assert receipt["inserted"] == 14
        warm = run("snapshot", "import", db, archive, "--policy", "release",
                   "--expect", args.archive, "--jobs", "2")
        assert warm["ok"] and warm["snapshot"] == receipt["source_snapshot"]
        assert warm["stats"]["query_executions"] == 0 and warm["stats"]["query_reused"] == 14, warm
        assert warm["reproducible_artifacts"] == 2
        build = run("build", db, "--policy", "release", "--out", Path(work) / "output")
        assert build["stats"]["query_executions"] == 0 and build["units"] == 2
        found = run("call", db, "graph.search", payload='{"kind":"function","text":"twice"}')
        subject = found["items"][0]["id"]
        result = run("call", db, "graph.execute", payload=json.dumps({"id": subject, "args": [40]}))
        assert result["result"] == 42 and result["stats"]["compilation_executions"] == 0
        print(json.dumps({"snapshot": warm["snapshot"], "verification": warm["stats"],
                          "artifact": build["artifact"], "execution": result}))
