#!/usr/bin/env python3
"""Create a padded Base64 filter through GraphC's public MCP interface."""

import argparse
import json
import string
import tempfile
from pathlib import Path

from agent import ARG, RESULT, Client, contract


def uid(n):
    return f"57000000-0000-4000-8000-{n:012d}"


DIGIT, GROUP, MAIN, DIGIT_RULE, GROUP_RULE, MAIN_RULE = map(uid, range(1, 7))
# Include both budgets everywhere this example reuses verification evidence.
# The universal prefix proof is more expensive than the two helper checks.
SOLVER = ["--solver-ms", "30000", "--solver-rlimit", "30000000"]
CAPACITY = 16 * 1024 * 1024
MAX_INPUT = CAPACITY // 4 * 3
LENGTH = ["input_length"]
WRITTEN = ["output_length"]
ALPHABET = string.ascii_uppercase + string.ascii_lowercase + string.digits + "+/"


def digit():
    # The implementation uses ranges. An independent lookup table specifies
    # every byte of the alphabet in the contract.
    return [
        "emit",
        [
            "if",
            ["lt", ARG, 26],
            ["add", ARG, 65],
            [
                "if",
                ["lt", ARG, 52],
                ["add", ARG, 71],
                ["if", ["lt", ARG, 62], ["sub", ARG, 4], ["if", ["eq", ARG, 62], 43, 47]],
            ],
        ],
    ]


def present(i):
    return ["lt", ["add", ARG, i], LENGTH]


def group():
    # Combine up to three bytes, zero-filling missing low bits.
    def byte(i):
        read = ["byte", ["add", ARG, i]]
        return ["if", present(i), read, 0] if i else read

    word = ["bit_or", ["shl", byte(0), 16], ["bit_or", ["shl", byte(1), 8], byte(2)]]

    def write(shift, requires=0):
        index = ["bit_and", ["lshr", ["local", 0], shift], 63]
        emit = ["call", DIGIT, index]
        return ["if", present(requires), emit, ["emit", 61]] if requires else emit

    # Array elements are strict, ordered operands. The result is the number
    # of emitted bytes, including any '=' padding.
    chars = ["array", write(18), write(12), write(6, 1), write(0, 2)]
    return ["let", word, ["length", chars]]


def main_body():
    groups = ["div", ["add", LENGTH, 2], 3]
    start = ["mul", ["local", 1], 3]
    step = ["add", ["local", 0], ["call", GROUP, start]]
    return ["assert", ["le", LENGTH, MAX_INPUT], ["fold", CAPACITY // 4, groups, 0, step]]


def alphabet():
    return ["literal", {"array": "i64", "length": 64}, list(ALPHABET.encode())]


def exact_group(start, offset):
    # Specify the four indices directly from adjacent bytes. This uses a
    # different decomposition from the implementation's packed 24-bit word.
    def available(i):
        return ["lt", ["add", start, i], LENGTH]

    a = ["byte", start]
    b = ["if", available(1), ["byte", ["add", start, 1]], 0]
    c = ["if", available(2), ["byte", ["add", start, 2]], 0]

    def expected(i, index, when=True):
        pos = ["add", offset, i] if offset != 0 else i
        return ["eq", ["output_byte", pos], ["if", when, ["at", alphabet(), index], 61]]

    first = expected(0, ["lshr", a, 2])
    second = expected(1, ["bit_or", ["shl", ["bit_and", a, 3], 4], ["lshr", b, 4]])
    third = expected(2, ["bit_or", ["shl", ["bit_and", b, 15], 2], ["lshr", c, 6]], available(1))
    fourth = expected(3, ["bit_and", c, 63], available(2))
    return ["and", ["and", first, second], ["and", third, fourth]]


def exact_prefix(completed):
    # For every group in the completed prefix, compare all four bytes
    # against the same specification we used for a single invocation.
    i = ["proof_index"]
    valid = ["and", ["ge", i, 0], ["lt", i, completed]]
    return ["if", valid, exact_group(["mul", i, 3], ["mul", i, 4]), True]


def claims():
    valid_digit = ["and", ["ge", ARG, 0], ["lt", ARG, 64]]
    mapped = [
        "and",
        ["eq", WRITTEN, 1],
        ["and", ["eq", RESULT, ["output_byte", 0]], ["eq", RESULT, ["at", alphabet(), ARG]]],
    ]
    yield DIGIT_RULE, "alphabet", contract(DIGIT, mapped, pre=valid_digit)
    valid_offset = ["and", ["ge", ARG, 0], ["lt", ARG, LENGTH]]
    shape = ["and", ["eq", WRITTEN, 4], ["and", ["eq", RESULT, 4], exact_group(ARG, 0)]]
    yield GROUP_RULE, "four_bytes", contract(GROUP, shape, [DIGIT_RULE], pre=valid_offset)

    groups = ["div", ["add", LENGTH, 2], 3]
    size = ["and", ["eq", RESULT, WRITTEN], ["eq", RESULT, ["mul", 4, groups]]]
    claim = contract(
        MAIN, ["and", size, exact_prefix(groups)], [GROUP_RULE], pre=["le", LENGTH, MAX_INPUT]
    )
    count, k = ["local", 0], ["local", 1]
    progress = ["and", ["eq", count, ["mul", 4, k]], ["eq", count, WRITTEN]]
    claim["invariant"] = ["and", progress, exact_prefix(k)]
    yield MAIN_RULE, "encoded_bytes", claim


def changes():
    def create(kind, id, name, payload):
        return {
            "op": "graph.create",
            "args": {"kind": kind, "id": id, "name": name, "payload": payload},
        }

    for id, name, params, effects, body in (
        (DIGIT, "write_digit", ["i64"], ["output"], digit()),
        (GROUP, "write_group", ["i64"], ["input", "output"], group()),
        (MAIN, "main", [], ["input", "output"], main_body()),
    ):
        yield create(
            "function",
            id,
            name,
            {"interface": {"params": params, "result": "i64"}, "effects": effects, "body": body},
        )
    for id, name, rule in claims():
        yield create("contract", id, name, rule)

    def test(n, subject, args, expected, output, **extras):
        return {
            "op": "graph.add_test",
            "args": {
                "id": uid(n),
                "subject": subject,
                "args": args,
                "expected": expected,
                "expected_output": output,
                **extras,
            },
        }

    yield test(10, DIGIT, [63], 47, "/")
    yield test(11, GROUP, [1], 4, "QUI=", input="xAB")
    for n, (data, expected) in enumerate(
        (
            ("", ""),
            ("f", "Zg=="),
            ("fo", "Zm8="),
            ("foo", "Zm9v"),
            ("foob", "Zm9vYg=="),
            ("fooba", "Zm9vYmE="),
            ("foobar", "Zm9vYmFy"),
            ({"hex": "00ff80fe"}, "AP+A/g=="),
        ),
        20,
    ):
        yield test(n, MAIN, [], len(expected), expected, input=data, suite="integration")


def create(bin_dir, database):
    with Client(
        bin_dir / "graph-mcp",
        database,
        "--structured-only",
        *SOLVER,
        "--policy",
        "release",
        "--jobs",
        "3",
        "-O2",
    ) as agent:
        call = agent.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=list(changes()))
        report = call("commit", tx=tx)
        sample = call("execute", id=MAIN, args=[], input="GraphC")
        repeated = call("verify")
        return {
            "snapshot": report["snapshot"],
            "entry": MAIN,
            "compilation_executions": report["stats"]["compilation_executions"],
            "tests": report["stats"]["test_executions"],
            "release_checks": report["obligations"],
            "sample": sample["output"]["data"],
            "warm_queries": repeated["stats"]["query_executions"],
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--db", type=Path, help="write to a new persistent store")
    args = parser.parse_args()
    if args.db and args.db.exists():
        parser.error("--db must name a new file")
    with tempfile.TemporaryDirectory() as work:
        result = create(args.bin, args.db or Path(work) / "base64.sqlite")
        print(json.dumps(result))


if __name__ == "__main__":
    main()
