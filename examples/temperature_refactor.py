#!/usr/bin/env python3
"""Extract one pure temperature conversion from a sensor and a local calculation."""

import argparse
import json
import tempfile
from pathlib import Path

from agent import ARG, Client


def run(binary, db):
    sensor = json.loads(Path(__file__).with_name("sensor.json").read_text())
    replay = sensor["changes"][1]["args"]["replay"]
    conversion = ["add", ["mul", ARG, 1.8], 32.0]
    sensor["changes"].extend(
        [
            {
                "op": "graph.create",
                "args": {
                    "id": "$local",
                    "kind": "function",
                    "name": "local_fahrenheit",
                    "payload": {
                        "interface": {"params": ["f64"], "result": "f64"},
                        "effects": [],
                        "body": conversion,
                    },
                },
            },
            {
                "op": "graph.add_test",
                "args": {"subject": "$local", "args": [0.0], "expected": 32.0},
            },
        ]
    )
    # Only the initial export declaration requires specification access.
    with Client(binary, db, "--allow-spec-changes") as setup:
        tx = setup.call("begin")["tx"]
        refs = setup.call("batch", tx=tx, **sensor)["refs"]
        base = setup.call("commit", tx=tx)["committed"]

    with Client(binary, db) as client:
        call = client.call
        pattern = ["add", ["mul", {"bind": "celsius", "type": "f64"}, 1.8], 32.0]
        matches = call("find", pattern=pattern, snapshot=base)
        assert matches["total"] == 2
        old_ids = {row["id"]: row["expression_id"] for row in matches["items"]}
        step = {"action": "extract", "pattern": pattern, "name": "to_fahrenheit", "expect": 2}
        preview = call("refactor", steps=[step], if_base=base)
        assert preview["verified"] and not preview["staged"]
        helper = preview["steps"][0]["helper"]["id"]
        assert preview["steps"][0]["signature"] == {
            "interface": {"params": ["f64"], "result": "f64"},
            "effects": [],
        }
        assert preview["affected"]["counts"] == {"function": 3, "module": 1, "test": 2}
        assert preview["verification"]["stats"]["external_replayed"] == 1
        assert preview["verification"]["stats"]["external_calls"] == 0
        print("Found both conversions. Verification replayed one sensor reading.")
        tx = call("begin")["tx"]
        staged = call("stage_review", tx=tx, review=preview["review"])
        assert staged["staged"] and staged["snapshot"] == preview["snapshot"]
        assert call("query", tx=tx, id=helper, fields=["body"])["body"] == conversion
        calls = call("find", tx=tx, operation="call", target=helper)
        assert {row["id"]: row["expression_id"] for row in calls["items"]} == old_ids
        assert call("find", target=helper)["total"] == 0
        new = call("commit", tx=tx)
        assert new["snapshot"] == preview["snapshot"]
        assert call("execute", entry="fahrenheit", args=[42], replay=replay)["result"] == 68.0
        assert call("execute", id=refs["local"], args=[100.0])["result"] == 212.0
        print(f"Committed {new['committed']}. Both callers use the pure helper {helper}.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(options.bin / "graph-mcp", Path(work) / "temperatures.sqlite")
