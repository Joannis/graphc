"""A trusted provider for one host-selected JSON file of Celsius readings."""

import json
import sys
from pathlib import Path

NAME = "sensors.temperature"


def grant(readings):
    return {
        "format": "graphc.capabilities/1",
        "grants": {
            NAME: {
                "interface": {"params": ["u32"], "result": "f64"},
                "command": [sys.executable, "-I", str(Path(__file__).resolve()), str(readings)],
                "max_calls": 8,
                "timeout_ms": 2000,
            }
        },
    }


def read_temperature(readings):
    request = json.load(sys.stdin)
    if request["name"] != NAME:
        raise ValueError("unexpected operation")
    (sensor,) = request["args"]
    with readings.open(encoding="utf-8") as file:
        return {"result": json.load(file)[str(sensor)]}


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--grant":
        response = grant(Path(sys.argv[2]).resolve())
    elif len(sys.argv) == 2:
        response = read_temperature(Path(sys.argv[1]))
    else:
        sys.exit("Usage: python3 sensor_provider.py [--grant] READINGS.json")
    print(json.dumps(response, allow_nan=False))
