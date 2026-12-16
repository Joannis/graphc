"""Launch a compiler-produced fixture in a separate resource-limited process."""
from pathlib import Path
import resource
import subprocess
import sys


def limits():
    for kind, requested in [(resource.RLIMIT_CPU, 3), (resource.RLIMIT_CORE, 0),
                            (resource.RLIMIT_FSIZE, 0), (resource.RLIMIT_NOFILE, 64),
                            (resource.RLIMIT_STACK, 8 * 1024**2)]:
        previous = resource.getrlimit(kind)[0]
        bound = requested if previous == resource.RLIM_INFINITY else min(previous, requested)
        resource.setrlimit(kind, (bound, bound))
    if sys.platform.startswith("linux"):
        resource.setrlimit(resource.RLIMIT_AS, (1024**3, 1024**3))


def native(executable, *args, status=0, data="", raw=False):
    path = Path(executable).resolve()
    result = subprocess.run([path, *map(str, args)], input=data, text=isinstance(data, str), env={},
                            cwd=path.parent, capture_output=True, timeout=8, preexec_fn=limits)
    assert result.returncode == status, (result.args, result.returncode, result.stderr)
    assert not (result.stdout if status else result.stderr), result
    output = result.stderr if status else result.stdout
    if raw:
        assert isinstance(output, bytes)
        return output
    return (output if isinstance(output, str) else output.decode()).rstrip("\n")
