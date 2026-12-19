"""Rebuild the checker as an independent, solver-free SDK consumer."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

source = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(source / "examples"))
from completion import demonstrate


cmake, build, binaries, config, compiler, cxx = sys.argv[1:]
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    producer, project, compiled = root / "producer", root / "project", root / "compiled"
    producer.mkdir()
    report = demonstrate(Path(binaries).resolve(), producer, False)
    proof = root / "proof.json"
    (producer / "exact.json").rename(proof)
    pin = report["theorem"]
    shutil.rmtree(producer)

    initial, sdk = root / "proof only", root / "relocated proof SDK"
    subprocess.run([cmake, "--install", build, "--config", config, "--component", "Certificates",
                    "--prefix", initial], check=True)
    initial.rename(sdk)
    assert sorted(p.name for p in (sdk / "bin").iterdir()) == ["graph-proof"]
    assert not (sdk / "include/graphc/Verification/Verification.h").exists()
    assert not (sdk / "include/graphc/Runtime").exists()
    assert not list(sdk.rglob("*graphc_verification*"))
    project.mkdir()
    # Use the same CLI source so the consumer needs the entire public checking
    # interface. It cannot reach private headers or link to a build-tree target.
    shutil.copyfile(source / "tools/graph-proof/main.cpp", project / "client.cpp")
    (project / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.25)
project(ProofClient LANGUAGES C CXX)
set(CMAKE_DISABLE_FIND_PACKAGE_MLIR TRUE)
find_package(GraphC 0.2 CONFIG REQUIRED COMPONENTS Certificates)
if(TARGET GraphC::Z3 OR TARGET GraphC::MLIR OR TARGET GraphC::Sodium OR
   TARGET GraphC::Verification OR TARGET GraphC::Compiler OR TARGET GraphC::runner OR
   DEFINED GRAPHC_Z3_LIBRARY OR DEFINED GRAPHC_SODIUM_LIBRARY)
  message(FATAL_ERROR "Checker-only client resolved a producer dependency")
endif()
add_executable(check client.cpp)
target_link_libraries(check PRIVATE GraphC::Certificates GraphC::Wire)
""")
    subprocess.run([cmake, "-G", "Ninja", "-S", project, "-B", compiled,
                    f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_C_COMPILER={compiler}",
                    f"-DCMAKE_CXX_COMPILER={cxx}"], check=True)
    subprocess.run([cmake, "--build", compiled], check=True)
    for check in (sdk / "bin/graph-proof", compiled / "check"):
        result = json.loads(subprocess.check_output([check, proof, "--expect", pin], cwd=root))
        assert result["status"] == "proven" and result["theorem"] == pin, result
        denied = subprocess.run([check, proof, "--expect", "0" * 64], cwd=root, capture_output=True)
        assert denied.returncode == 1 and "pin mismatch" in json.loads(denied.stderr)["message"]
