"""Print a semantic request for checking a small ID file, independent of the catalog."""

import json

LOW = ["arg", 0]
HIGH = ["arg", 1]
RESULT = ["result"]
ROW = {"record": {"id": "i64"}}
PARSED = {"ok": ROW, "error": "i64"}
SYNTAX = ["error", ROW, 1]
RANGE = ["error", ROW, 2]


def all_of(items):
    result = items[0]
    for item in items[1:]:
        result = ["and", result, item]
    return result


def document_law():
    """Enumerate the three valid widths and specify decimal place values directly."""
    expected = SYNTAX
    for digits in range(1, 4):
        conditions = [["eq", ["byte", i], ord(c)] for i, c in enumerate('{"id":')]
        value = 0
        for pos in range(digits):
            code = ["byte", 6 + pos]
            minimum = 49 if pos == 0 and digits > 1 else 48
            conditions.extend([["ge", code, minimum], ["le", code, 57]])
            value = ["add", value, ["mul", ["sub", code, 48], 10 ** (digits - pos - 1)]]
        conditions.append(["eq", ["byte", 6 + digits], ord("}")])
        valid = ["and", ["le", LOW, value], ["le", value, HIGH]]
        row = ["ok", "i64", ["record", {"id": value}]]
        parse = ["if", all_of(conditions), ["if", valid, row, RANGE], SYNTAX]
        expected = ["if", ["eq", ["input_length"], 7 + digits], parse, expected]
    return ["eq", RESULT, expected]


def historical_document():
    return {
        "params": ["i64", "i64"],
        "output": PARSED,
        "effects": ["input.read"],
        "required_effects": ["input.read"],
        "constraints": {"allocations": 0},
        "evidence": ["formal_proof", "unit"],
        "steps": [
            {"args": [], "output": {"vector": "u8", "capacity": 10}},
            {"args": [["step", 0]], "output": {"string": 10}},
            {"args": [["step", 1]], "output": PARSED},
            {"args": [["step", 2], LOW, HIGH]},
        ],
        "ensures": document_law(),
        "test": {
            "args": [20, 200],
            "input": {"hex": b'{"id":42}'.hex()},
            "expected": {"ok": {"id": 42}},
        },
    }


def document():
    """3.x propagates each failure before invoking the next stage."""
    plan = historical_document()
    plan["recovery"] = {"format": "graphc.obligations/1", "operations": {}}
    for step in plan["steps"][:2]:
        step["output"] = {"ok": step["output"], "error": "i64"}
    size = ["input_length"]
    ascii_input = all_of(
        [["if", ["lt", i, size], ["le", ["byte", i], 127], True] for i in range(10)]
    )
    plan["ensures"][2] = [
        "if",
        ["gt", size, 10],
        ["error", ROW, 3],
        ["if", ascii_input, plan["ensures"][2], ["error", ROW, 4]],
    ]
    return plan


if __name__ == "__main__":
    print(json.dumps({"request": document()}))
