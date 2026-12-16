"""Run either half of a compatible-worker test. Only the CAS directory is transferred."""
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
args = parser.parse_args()
fixture = (Path(__file__).parents[2] / "examples/increment.json").read_text()


def run(*words, payload=""):
    return json.loads(subprocess.run([args.cli, *words], input=payload, text=True,
                                     check=True, stdout=subprocess.PIPE, timeout=30).stdout)


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "worker.sqlite"
    if args.role == "produce":
        key = Path(work) / "sign.gckey"
        worker = run("cache", "keygen", key)["worker"]
        cold = run("apply", db, "--policy", "critical", payload=fixture)
        assert cold["ok"] and cold["stats"]["test_executions"] == 1
        assert cold["staging_stats"]["verification_executions"] == 1
        bundle = run("cache", "export", db, args.directory, "--sign", key)
        assert bundle["worker"] == worker and bundle["records"] == 6
        print("worker=" + worker)
        print("manifest=" + bundle["manifest"])
    else:
        if not args.trust or not args.manifest:
            parser.error("consume requires --trust and --manifest")
        receipt = run("cache", "import", db, args.directory, args.manifest, "--trust", args.trust)
        assert receipt["inserted"] == 6
        warm = run("apply", db, "--policy", "critical", payload=fixture)
        assert warm["ok"] and warm["snapshot"] == receipt["source_snapshot"]
        assert warm["staging_stats"]["query_executions"] == 0
        assert warm["stats"]["query_executions"] == 0 and warm["stats"]["query_reused"] == 6, warm
        subject = json.loads(fixture)["changes"][0]["args"]["id"]
        result = run("call", db, "graph.execute", payload=json.dumps({"id": subject, "args": [41]}))
        assert result["result"] == 42 and result["stats"]["compilation_executions"] == 0
        print(json.dumps({"staging": warm["staging_stats"],
                          "verification": warm["stats"], "execution": result}))
