"""Restrict a value to the interval between two unordered limits."""

import json


def interval(t="u16"):
    a, b, x = [["arg", i] for i in range(3)]
    result = ["result"]

    def ordered(lo, hi):
        return ["and", ["le", lo, result], ["le", result, hi]]

    return {
        "params": [t, t, t],
        "output": t,
        "effects": [],
        "evidence": ["unit", "formal_proof"],
        "steps": [
            {"args": [a, b], "ensures": ordered_bounds("le")},
            {"args": [a, b], "ensures": ordered_bounds("ge")},
            {"args": [x, ["step", 0], ["step", 1]], "output": t},
        ],
        "ensures": ["or", ordered(a, b), ordered(b, a)],
        "test": {"args": [90, 8, 2], "expected": 8},
    }


def ordered_bounds(op):
    return ["and", [op, ["result"], ["arg", 0]], [op, ["result"], ["arg", 1]]]


if __name__ == "__main__":
    print(json.dumps({"request": interval()}))
