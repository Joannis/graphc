import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli = sys.argv[1]
with tempfile.TemporaryDirectory() as tmp:
    db = Path(tmp) / "program.sqlite"
    def build(label, *options):
        out = Path(tmp) / (label + ".o")
        result = json.loads(subprocess.check_output([cli, "demo", db, "--object", out, *options]))
        assert result["result"] == 42 and result["jit_links"] == 1, result
        data = out.read_bytes()
        assert data[:4] in (b"\xcf\xfa\xed\xfe", b"\x7fELF")
        return result, data

    cold, first = build("cold")
    warm, second = build("warm")
    fresh, third = build("fresh", "--no-cache")
    assert cold["compilation_executions"] == fresh["compilation_executions"] == 1
    assert warm["compilation_executions"] == 0 and warm["compilation_reused"] == 1
    # Validate the type check, MLIR materialization, LLVM lowering and object.
    assert warm["query_executions"] == 0 and warm["cache_validations"] == warm["query_reused"] == 4
    for r in (cold, fresh):
        assert r["query_executions"] == 4 and r["cache_validations"] == r["query_reused"] == 0
    assert cold["snapshot"] == warm["snapshot"] == fresh["snapshot"]
    assert cold["object"] == warm["object"] == fresh["object"]
    assert first == second == third
    blocked = subprocess.run([cli, "demo", db, "--object", db], capture_output=True)
    assert blocked.returncode == 1 and json.loads(blocked.stderr)["error"] == "file"
    assert build("after")[0]["compilation_executions"] == 0
    def verify(*options):
        return json.loads(subprocess.check_output(
            [cli, "verify", db, "--policy", "tested", "--verbose", *options]))
    checked, cached, recomputed = verify(), verify(), verify("--no-cache")
    assert checked["ok"] and checked["stats"]["test_executions"] == 1
    assert checked["results"] == cached["results"] == recomputed["results"]
    assert {row["kind"]: row["status"] for row in checked["results"]} == {
        "test": "passed", "contract": "proven"}
    assert checked["stats"]["solver_checks"] == 1
    for field in ("compilation_executions", "test_executions", "verification_executions",
                  "query_executions", "jit_links", "solver_checks"):
        assert cached["stats"][field] == 0, cached
    assert cached["stats"]["cache_validations"] > 0
    assert recomputed["stats"]["test_executions"] == 1
