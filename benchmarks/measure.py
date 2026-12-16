"""Time a single CLI process and read its structured result."""

import json
import os
import subprocess
import sys
import tempfile
from time import perf_counter_ns


def measure(*cmd, args=None):
    # wait4 reports one process's peak instead of a cumulative maximum that
    # would include the graph seeder or previously timed reference binaries.
    with tempfile.TemporaryFile() as request, tempfile.TemporaryFile() as response:
        if args is not None:
            request.write(json.dumps(args).encode())
            request.seek(0)
        start = perf_counter_ns()
        with subprocess.Popen(cmd, stdin=request, stdout=response) as child:
            _, status, usage = os.wait4(child.pid, 0)
            elapsed = perf_counter_ns() - start
            child.returncode = os.waitstatus_to_exitcode(status)
            if child.returncode:
                raise RuntimeError(f"{cmd[0]} returned {child.returncode}")
        response.seek(0)
        value = json.load(response)
    scale = 1 if sys.platform == "darwin" else 1024
    return value, {"elapsed_ns": elapsed, "peak_bytes": usage.ru_maxrss * scale}
