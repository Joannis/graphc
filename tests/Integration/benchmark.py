"""Use real benchmark trials to exercise the report and its rejection paths."""
from pathlib import Path
import json
import subprocess
import sys
import tempfile

bench = Path(__file__).resolve().parents[2] / "benchmarks"
binary = Path(sys.argv[1])


def report(file, *options, succeeds=True):
    p = subprocess.run([sys.executable, bench / "summarize.py", file, *options],
                       text=True, capture_output=True, timeout=10)
    assert (p.returncode == 0) == succeeds, p
    return p.stdout


with tempfile.TemporaryDirectory() as work:
    file = Path(work) / "trials.jsonl"
    for mode in ("graph", "authoring", "pipeline"):
        with file.open("w") as out:
            subprocess.run([sys.executable, bench / "run.py", "--bin", binary,
                            "--sizes", "10", "--jobs", "2", "--mode", mode],
                           stdout=out, check=True, timeout=150)
        summary = report(file)
        assert all(shape in summary for shape in ("chain", "tree", "shared", "fanout", "recursive"))
    assert "0 / 40" in summary and "7 / 33" in summary and "1 / 39" in summary
    assert "Parallel scaling" in report(file, "--scaling")
    lines = file.read_text().splitlines()
    file.write_text("\n".join(lines[:-1]))
    report(file, succeeds=False)
    failed = json.loads(lines[0])
    failed["matches_disabled"] = False
    file.write_text("\n".join([json.dumps(failed), *lines[1:]]))
    report(file, succeeds=False)

    with file.open("w") as out:
        subprocess.run([sys.executable, bench / "run.py", "--bin", binary, "--sizes", "12",
                        "--mode", "evidence", "--jobs", "2"], check=True, stdout=out, timeout=90)
    summary = report(file)
    assert "pairs" in summary and "fanout" in summary and "0 / 40" in summary
    data = [json.loads(line) for line in file.read_text().splitlines()]
    for row in data:
        if row["phase"] in ("leaf", "high_fanout", "contract_preserving"):
            assert row["incremental"]["proofs_executed"] == 1
            expected = 2 if row["shape"] == "pairs" else 4
            assert row["incremental"]["verify"]["test_executions"] == expected
    data[2]["incremental"]["proofs_executed"] = 2
    file.write_text("\n".join(json.dumps(row) for row in data))
    report(file, succeeds=False)
