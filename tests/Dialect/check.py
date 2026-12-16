"""Run the same dialect fixtures when the LLVM package omits lit."""
from pathlib import Path
import subprocess
import sys

optimizer, filecheck = sys.argv[1:]
fixtures = sorted(Path(__file__).parent.glob("*.mlir"))
assert fixtures
for fixture in fixtures:
    invalid = fixture.name.endswith(".invalid.mlir")
    checks = [("--emit-llvm", "ERROR")] if invalid else [
        ("--lower-to-llvm", "CHECK"), ("--emit-llvm", "IR")]
    for mode, prefix in checks:
        p = subprocess.run([optimizer, mode], input=fixture.read_bytes(), capture_output=True,
                           timeout=15)
        assert p.returncode == int(invalid), (fixture, p)
        subprocess.run([filecheck, fixture, "--check-prefix=" + prefix],
                       input=p.stderr if invalid else p.stdout, check=True, timeout=15)
