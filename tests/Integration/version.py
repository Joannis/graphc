import json
import subprocess
import sys

info = json.loads(subprocess.check_output([sys.argv[1], "version"]))
assert info["protocol"] == 1
assert info["worker_isolation"] in ("process", "linux_seccomp")
assert info["llvm"].startswith("22.1.8")
assert info["graphc"] and info["sqlite"]
