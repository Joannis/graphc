"""Generate narrow launcher grants or answer one request for a preselected file or clock."""

import argparse
import json
import os
import stat
import sys
import time
from pathlib import Path

CHUNK = {"vector": "u8", "capacity": 32}
FILE_ERRORS = ["invalid_range", "permission_denied", "not_found", "io_failure", "invalid_reply"]
INTERFACES = {
    "io.read_at": {"params": ["i64", "i64"], "result": CHUNK},
    "io.write_at": {"params": ["i64", CHUNK], "result": "i64"},
    "time.unix_ns": {"params": [], "result": "i64"},
    "io.read_at_checked": {
        "params": ["i64", "i64"],
        "result": {"ok": CHUNK, "error": {"enum": [*FILE_ERRORS, "insufficient_memory"]}},
    },
    "io.write_at_checked": {
        "params": ["i64", CHUNK],
        "result": {"ok": "i64", "error": {"enum": [*FILE_ERRORS, "short_write"]}},
    },
    "time.unix_ns_checked": {
        "params": [],
        "result": {"ok": "i64", "error": {"enum": ["clock_unavailable", "overflow"]}},
    },
}


def grant(name, path=None):
    command = [sys.executable, "-I", str(Path(__file__).resolve()), "--serve", name]
    if path is not None:
        if not path.is_file():
            raise ValueError("select an existing regular file")
        command.append(str(path.resolve(strict=True)))
    return {"interface": INTERFACES[name], "command": command, "max_calls": 256, "timeout_ms": 2000}


def operation(name, args, path):
    if name == "time.unix_ns":
        return time.time_ns()
    offset, arg = args
    if offset < 0:
        raise ValueError("negative offset")
    read = name == "io.read_at"
    mode = os.O_RDONLY if read else os.O_WRONLY
    fd = os.open(path, mode | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            raise OSError("expected a regular file")
        if read:
            if not 0 <= arg <= 32:
                raise ValueError("invalid read size")
            return list(os.pread(fd, arg, offset))
        if name != "io.write_at" or offset > info.st_size or len(arg) > 32:
            raise ValueError("invalid write")
        return os.pwrite(fd, bytes(arg), offset)
    finally:
        os.close(fd)


def serve(name, path=None):
    request = json.load(sys.stdin)
    if request["name"] != name or name not in INTERFACES:
        raise ValueError("unexpected operation")
    if not name.endswith("_checked"):
        return operation(name, request["args"], path)
    if name == "time.unix_ns_checked":
        try:
            now = time.time_ns()
        except OverflowError:
            return {"error": "overflow"}
        except OSError:
            return {"error": "clock_unavailable"}
        if not -(2**63) <= now < 2**63:
            return {"error": "overflow"}
        return {"ok": now}
    try:
        return {"ok": operation(name.removesuffix("_checked"), request["args"], path)}
    except PermissionError:
        return {"error": "permission_denied"}
    except FileNotFoundError:
        return {"error": "not_found"}
    except (ValueError, OverflowError):
        return {"error": "invalid_range"}
    except OSError:
        return {"error": "io_failure"}


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "--serve":
        print(json.dumps({"result": serve(*sys.argv[2:])}))
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--read", type=Path, help="allow reads from this file")
    parser.add_argument("--write", type=Path, help="allow modifying this file")
    parser.add_argument("--clock", action="store_true", help="allow access to the Unix clock")
    parser.add_argument(
        "--legacy", action="store_true", help="grant only the historical 1.x/2.x interfaces"
    )
    args = parser.parse_args()
    grants = {}
    for selected, operation_name in (
        (args.read, "io.read_at"),
        (args.write, "io.write_at"),
        (args.clock, "time.unix_ns"),
    ):
        if selected:
            name = operation_name if args.legacy else operation_name + "_checked"
            grants[name] = grant(name, selected if isinstance(selected, Path) else None)
    if not grants:
        parser.error("select at least one capability")
    print(json.dumps({"format": "graphc.capabilities/1", "grants": grants}, indent=2))


if __name__ == "__main__":
    main()
