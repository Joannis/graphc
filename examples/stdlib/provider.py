"""Generate narrow launcher grants or answer one request for a preselected file or clock."""

import argparse
import json
import os
import stat
import sys
import time
from pathlib import Path

CHUNK = {"vector": "u8", "capacity": 32}
INTERFACES = {
    "io.read_at": {"params": ["i64", "i64"], "result": CHUNK},
    "io.write_at": {"params": ["i64", CHUNK], "result": "i64"},
    "time.unix_ns": {"params": [], "result": "i64"},
}


def grant(name, path=None):
    command = [sys.executable, "-I", str(Path(__file__).resolve()), "--serve", name]
    if path is not None:
        if not path.is_file():
            raise ValueError("select an existing regular file")
        command.append(str(path.resolve(strict=True)))
    return {"interface": INTERFACES[name], "command": command, "max_calls": 256, "timeout_ms": 2000}


def serve(name, path=None):
    request = json.load(sys.stdin)
    if request["name"] != name:
        raise ValueError("unexpected operation")
    if name == "time.unix_ns":
        return time.time_ns()
    offset, arg = request["args"]
    if offset < 0:
        raise ValueError("negative offset")
    read = name == "io.read_at"
    mode = os.O_RDONLY if read else os.O_WRONLY
    fd = os.open(path, mode | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            raise ValueError("expected a regular file")
        if read:
            if not 0 <= arg <= 32:
                raise ValueError("invalid read size")
            return list(os.pread(fd, arg, offset))
        if name != "io.write_at" or offset > info.st_size or len(arg) > 32:
            raise ValueError("invalid write")
        return os.pwrite(fd, bytes(arg), offset)
    finally:
        os.close(fd)


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "--serve":
        print(json.dumps({"result": serve(*sys.argv[2:])}))
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--read", type=Path, help="allow reads from this file")
    parser.add_argument("--write", type=Path, help="allow modifying this file")
    parser.add_argument("--clock", action="store_true", help="allow access to the Unix clock")
    args = parser.parse_args()
    grants = {}
    if args.read:
        grants["io.read_at"] = grant("io.read_at", args.read)
    if args.write:
        grants["io.write_at"] = grant("io.write_at", args.write)
    if args.clock:
        grants["time.unix_ns"] = grant("time.unix_ns")
    if not grants:
        parser.error("select at least one capability")
    print(json.dumps({"format": "graphc.capabilities/1", "grants": grants}, indent=2))


if __name__ == "__main__":
    main()
