"""Print a request for two verified writes sharing one GraphC arena."""

import json

from verified import RESULT, all_of


def two_words():
    claims = [
        ["eq", RESULT, 2],
        ["eq", ["output_length"], 4],
        ["eq", ["memory_peak"], 50],
        ["eq", ["memory_used"], 0],
    ]
    calls = []
    for i in range(2):
        argument = ["arg", i]
        word = ["cast", "i64", argument]
        claims.extend(
            [
                ["eq", ["output_byte", 2 * i], ["lshr", word, 8]],
                ["eq", ["output_byte", 2 * i + 1], ["bit_and", word, 255]],
            ]
        )
        # Require a storage operation at each site to exercise the allocating
        # implementation. The wrapper must establish the peak across both.
        calls.append(
            {
                "capability": "encoding.u16_be",
                "required_effects": ["heap.allocate"],
                "args": [argument],
            }
        )
    return {
        "params": ["u16", "u16"],
        "output": "i64",
        "steps": calls,
        "ensures": all_of(claims),
        "memory_bytes": 50,
        "evidence": ["formal_proof", "resource_analysis"],
        "constraints": {
            "maximum_auxiliary_memory": 50,
            "allocations": 2,
            "output_bytes": 4,
            "max_execution_steps": 47,
            "call_depth": 2,
            "complexity": "constant",
        },
        "test": {"args": [4660, 43981], "expected": 2, "expected_output": {"hex": "1234abcd"}},
    }


if __name__ == "__main__":
    print(json.dumps({"request": two_words()}, separators=(",", ":")))
