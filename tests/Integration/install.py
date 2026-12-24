"""Build a C++ consumer from a relocated installation, then exercise both frontends."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cmake, build, source, config, compiler, cxx, z3_include, z3_library = sys.argv[1:]
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    first, sdk = root / "initial prefix", root / "relocated GraphC"
    subprocess.run([cmake, "--install", build, "--config", config, "--prefix", first], check=True)
    first.rename(sdk)
    for filename in ("Sem.td", "Sem.h.inc", "SemDialect.h.inc"):
        assert (sdk / "include/graphc/Dialect/Semantic" / filename).is_file()
    for path in sdk.rglob("GraphC*.cmake"):
        text = path.read_text()
        assert str(first) not in text and str(build) not in text, path
    consumer = root / "consumer"
    subprocess.run([cmake, "-G", "Ninja", "-S", source, "-B", consumer,
                    f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_C_COMPILER={compiler}",
                    f"-DCMAKE_CXX_COMPILER={cxx}",
                    # Dependencies are supplied by the consumer, not baked into the SDK.
                    f"-DGRAPHC_Z3_INCLUDE={z3_include}",
                    f"-DGRAPHC_Z3_LIBRARY={z3_library}"], check=True)
    subprocess.run([cmake, "--build", consumer], check=True)
    def run(*cmd):
        return json.loads(subprocess.check_output(cmd))
    for count in (1, 0):
        report = run(consumer / "increment", root / "increment.sqlite")
        assert report["result"] == 42
        assert report["equivalence"]["status"] == "proven"
        assert report["proof_stats"]["solver_checks"] == count, report
        assert report["proof_stats"]["jit_links"] == 0
        for key in ("compilation_executions", "test_executions", "verification_executions"):
            assert report["stats"][key] == count, report
    assert run(sdk / "bin/graphc", "demo", root / "demo.sqlite")["result"] == 42
    app = root / "double"
    run(sdk / "bin/graphc", "build", root / "demo.sqlite", "--exe", app)
    assert native(app, 21) == "42"
    assert (sdk / "bin/graph-proof").is_file()
    assert (sdk / "include/graphc/Verification/Certificate.h").is_file()
    assert (sdk / "include/graphc/Runtime/Library.h").is_file()
    assert (sdk / "include/graphc/Packages/Native.h").is_file()
    subprocess.run([compiler, "-std=c11", "-I", sdk / "include", "-fsyntax-only",
                    Path(__file__).with_name("native_probe.c")], check=True)
    library = root / "pkg"
    packaged = run(sdk / "bin/graphc", "build", root / "demo.sqlite", "--library", library)
    assert packaged["stats"]["query_executions"] == 0
    assert (library / "libgraphc.a").stat().st_size == packaged["archive_bytes"]
