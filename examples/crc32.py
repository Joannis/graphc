#!/usr/bin/env python3
"""Build a CRC-32 command from immutable graph data and two functions over MCP."""

import argparse
import json
import tempfile
from pathlib import Path

from agent import ARG, RESULT, Client, contract, function


def uid(n):
    return f"5a000000-0000-4000-8000-{n:012d}"


TABLE, SHIFT, MAIN, SHIFT_RULE, MAIN_RULE = map(uid, range(1, 6))
MAX_INPUT = 16 * 1024 * 1024
MASK = 0xFFFFFFFF
# Reflected CRC-32 polynomial and complements from RFC 1952, appendix 8.
POLY = 0xEDB88320
OPTIONS = ["-O2", "--solver-ms", "20000", "--policy", "release"]


def table():
    values = []
    for value in range(16):
        for _ in range(4):
            value = (value >> 1) ^ (POLY if value & 1 else 0)
        values.append(value)
    return {
        "format": "graphc.constant/1",
        "resources": {"type": {"array": "i64", "length": 16}, "value": values},
    }


def word(value):
    return ["and", ["ge", value, 0], ["le", value, MASK]]


def changes():
    def create(kind, id, name, payload):
        return {
            "op": "graph.create",
            "args": {"kind": kind, "id": id, "name": name, "payload": payload},
        }

    # The update uses a four-bit lookup. Its contract independently performs
    # four single-bit transitions and never reads the table.
    k = ["at", ["const", TABLE], ["bit_and", ARG, 15]]
    shift = ["bit_xor", ["lshr", ARG, 4], k]
    yield create("function", SHIFT, "nibble", function(shift))
    yield create("constant", TABLE, "crc32_table", table())
    state = ["local", 0]
    odd = ["ne", ["bit_and", state, 1], 0]
    step = ["bit_xor", ["lshr", state, 1], ["if", odd, POLY, 0]]
    exact = ["eq", RESULT, ["fold", 4, 4, ARG, step]]
    spec = contract(SHIFT, ["and", word(RESULT), exact], pre=word(ARG))
    yield create("contract", SHIFT_RULE, "four_bit_transition", spec)

    mixed = ["bit_xor", state, ["byte", ["local", 1]]]
    update = ["call", SHIFT, ["call", SHIFT, mixed]]
    accumulated = ["fold", MAX_INPUT, ["input_length"], MASK, update]
    yield create(
        "function",
        MAIN,
        "main",
        {
            "interface": {"params": [], "result": "i64"},
            "effects": ["input"],
            "body": ["bit_xor", accumulated, MASK],
        },
    )
    entry = contract(MAIN, word(RESULT), [SHIFT_RULE])
    entry["invariant"] = word(state)
    yield create("contract", MAIN_RULE, "bounded_state", entry)

    for n, value in enumerate((0, 1, 15, 16, MASK), start=10):
        expected = value
        for _ in range(4):
            expected = (expected >> 1) ^ (POLY if expected & 1 else 0)
        yield {
            "op": "graph.add_test",
            "args": {"id": uid(n), "subject": SHIFT, "args": [value], "expected": expected},
        }
    for n, (data, expected) in enumerate(
        (
            ("", 0),
            ("123456789", 0xCBF43926),
            ({"hex": "00"}, 0xD202EF8D),
            ({"hex": "ff"}, 0xFF000000),
        ),
        start=20,
    ):
        yield {
            "op": "graph.add_test",
            "args": {
                "id": uid(n),
                "subject": MAIN,
                "suite": "integration",
                "args": [],
                "input": data,
                "expected": expected,
            },
        }


def create(binary, database):
    with Client(
        binary / "graph-mcp", database, "--structured-only", "--jobs", "3", *OPTIONS
    ) as agent:
        call = agent.call
        edits = list(changes())
        preview = call("preview", changes=edits)
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=edits, if_review=preview["review"])
        report = call("commit", tx=tx)
        sample = call("execute", id=MAIN, args=[], input="123456789")
        return {
            "snapshot": report["snapshot"],
            "entry": MAIN,
            "table": TABLE,
            "release_checks": report["obligations"],
            "tests": report["stats"]["test_executions"],
            "compilation_executions": report["stats"]["compilation_executions"],
            "reproduction_compilations": report["stats"]["reproduction_compilations"],
            "sample": sample["result"],
            "warm_queries": call("verify")["stats"]["query_executions"],
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--db", type=Path, help="write to a new persistent store")
    args = parser.parse_args()
    if args.db and args.db.exists():
        parser.error("--db must name a new file")
    with tempfile.TemporaryDirectory() as work:
        result = create(args.bin, args.db or Path(work) / "crc32.sqlite")
        print(json.dumps(result))


if __name__ == "__main__":
    main()
