"""Cross-check a single revision across two or more local build configurations."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from completion import demonstrate


def verify_snapshot(tools, root, artifacts):
    expected = None
    for binaries in tools:
        for mode, flags in (("current", []), ("warm", []), ("fresh", ["--no-cache"])):
            result = json.loads(subprocess.check_output([
                binaries / "graphc", "verify", root / "tracker.sqlite",
                "--policy-file", root / "policy.json", "--verbose", *flags], timeout=60))
            analyses = sorted((r["op"], r["rule"], r["evidence"], r["status"])
                              for r in result["results"] if r["kind"] == "analysis")
            assert result["ok"] and result["analysis_checks"] == len(analyses) == 7
            assert set(artifacts.values()) <= {a[2] for a in analyses}
            if expected is None:
                expected = analyses
            assert analyses == expected, (binaries, mode, analyses)
            stats = result["stats"]
            if mode == "warm":
                assert stats["query_executions"] == stats["solver_checks"] == 0, stats
                assert stats["query_reused"] > 0
            if mode == "fresh":
                assert stats["query_reused"] == 0 and stats["solver_checks"] > 0, stats
            print(binaries.name, mode, "executed", stats["query_executions"],
                  "reused", stats["query_reused"], "solver checks", stats["solver_checks"])


def check_detached(tools, pin, proof):
    wrong = ("1" if pin[0] == "0" else "0") + pin[1:]
    altered = json.loads(proof)
    next(iter(altered["proofs"].values()))["rules"].pop()
    missing_rule = json.dumps(altered).encode()
    expected = None
    with tempfile.TemporaryDirectory() as work:
        for binaries in tools:
            checker = binaries / "graph-proof"
            for digest, data in ((pin, proof), (wrong, proof), (pin, missing_rule)):
                process = subprocess.run([checker, "-", "--expect", digest], input=data,
                                         capture_output=True, cwd=work, timeout=30)
                if digest != pin or data != proof:
                    assert process.returncode == 1 and not process.stdout
                    error = json.loads(process.stderr)
                    assert "error" in error and ("pin mismatch" in error["message"]) == (digest != pin)
                    continue
                assert process.returncode == 0, process.stderr
                result = json.loads(process.stdout)
                assert result["status"] == "proven" and result["theorem"] == pin
                if expected is None:
                    expected = result
                assert expected == result, (checker, result)
            assert not list(Path(work).iterdir())


def main(tools):
    for index, producer in enumerate(tools):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            report = demonstrate(producer, root, False)
            if index == 0:
                verify_snapshot(tools, root, report["verified_artifacts"])
            proof = (root / "exact.json").read_bytes()
            # This pin came from the reviewed graph, independently of the file.
            pin = report["theorem"]
        check_detached(tools, pin, proof)
        print(producer.name, "proof accepted by", len(tools), "checkers",
              "with wrong pins and incomplete proofs rejected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, nargs="+", required=True)
    paths = [path.resolve() for path in parser.parse_args().bin]
    if len(set(paths)) < 2:
        parser.error("supply at least two different build directories")
    main(paths)
