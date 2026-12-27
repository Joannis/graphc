"""Check the existing backend validation boundary for two sequential folds."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from flow import create
from service import Client
from specializations import a, b, stage


def fold(count, seed, increment):
    return ["fold", 4096, count, seed, ["add", ["local", 0], increment]]


def observe(tools, database):
    first = fold(a, 0, 1)
    fixtures = [
        create("first_control", ["i64"], "i64", first, effects=[]),
        create("second_control", ["i64", "i64"], "i64", fold(a, b, 2), effects=[]),
        create("sequential", ["i64", "i64"], "i64", ["let", first, fold(b, ["local", 0], 2)], effects=[]),
    ]
    with Client(tools / "graph-mcp", database, "--solver-ms", "12000") as client:
        ids = stage(client.call, fixtures)
        reports = {name: client.call("validate_translation", id=ids[name], request={"stage": "backend"})
                   for name in ("first_control", "second_control", "sequential")}
        for name in ("first_control", "second_control"):
            report = reports[name]
            assert report["status"] == "proven" and report["machine_code_checked"], report
        boundary = reports["sequential"]
        assert boundary["status"] == "unsupported", boundary
        assert boundary["reason"] == "SMT loop expansion is limited to 64 iterations", boundary
        observed = client.call("execute", id=ids["sequential"], inputs=[[0, 0], [4, 0], [0, 9], [4, 9]])
        assert observed["results"] == [0, 4, 18, 22], observed
    return {"control_statuses": [reports[name]["status"] for name in ("first_control", "second_control")],
            "sequential_status": boundary["status"], "reason": boundary["reason"], "execution": observed["results"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    options = parser.parse_args()
    with TemporaryDirectory(prefix="graphc-sequential-loop-") as temporary:
        print(json.dumps(observe(options.bin.resolve(), Path(temporary) / "exercise.sqlite"), sort_keys=True))


if __name__ == "__main__":
    main()
