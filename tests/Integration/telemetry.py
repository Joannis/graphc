"""Independent byte-oriented differential oracle for the MCP-authored CSV command."""
import json
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile

from native_program import native

cli, server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client
from telemetry import ADD, DIGIT, EXPECTED, MAIN, SAMPLE, author, uid
from refactor import extract


def graph(*args, data=b""):
    result = subprocess.run([cli, *args], input=data, capture_output=True, timeout=60)
    assert result.returncode == 0 and not result.stderr, (result.args, result.stdout, result.stderr)
    return json.loads(result.stdout)


def reference(raw, threshold):
    channels = [[], [], [], []]
    blank = invalid = valid = 0
    rows = raw.split(b"\n")
    for number, line in enumerate(rows):
        if number == len(rows) - 1:
            if not line:
                continue
        elif line.endswith(b"\r"):
            line = line[:-1]
        if not line:
            blank += 1
        elif re.fullmatch(rb"[0-3],-?[0-9]{1,6}", line):
            channel, value = map(int, line.split(b","))
            channels[channel].append(value)
            valid += 1
        else:
            invalid += 1

    def summarize(values):
        if not values:
            return {"error": "empty"}
        total, count = sum(values), len(values)
        mean = (abs(total) // count) * (-1 if total < 0 else 1)
        return {"ok": {"count": count, "max": max(values), "min": min(values), "sum": total,
                       "alerts": sum(v >= threshold for v in values), "mean": mean}}

    return dict(valid=valid, invalid=invalid, blank=blank, threshold=threshold,
                channels=list(map(summarize, channels)))


def inputs():
    yield SAMPLE.encode(), 10
    yield b"2,0\n", 0  # One real zero reading and three empty channels.
    yield (Path(examples) / "readings.csv").read_bytes(), 10
    for data in [b"", b"\n\n\r\n", b"\r", b"0,1\r", b"1,5\r\n2,-6\r\n1,4",
                 b"0,-7\n0,-2\n3,000010\n3,-000000", b"1,2\r\r\n1,3\r4\n\r\n",
                 b"0,+0\n0,-\n2,.1\n0,1  \n0,7,9\n1,\x00\n\xff,-1\n0,1\n1",
                 b"1,999999\n2,-999999\n3,-1000000\n4,2\n00,3\n 3,8\n3,0",
                 b"\n".join(b"2," + bytes([i]) for i in range(256))]:
        yield data, 0
    rng = random.Random(98471)
    for count, threshold in [(50, -(2**63)), (50, 2**63-1), (1024, -82), (30000, 50)]:
        data = bytearray()
        for _ in range(count):
            if rng.randrange(5):
                data.extend(f"{rng.randrange(4)},{rng.randint(-999999, 999999)}".encode())
            else:
                data.extend(rng.randbytes(rng.randrange(12)))
            data.extend(rng.choice((b"\n", b"\r\n")))
        yield bytes(data), threshold


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    database = root / "telemetry.sqlite"
    created = author(server, database)
    assert created["checks"] == 19 and created["cases"] == 520 and created["tests"] == 10
    assert reference(SAMPLE.encode(), 10) == EXPECTED
    warm = graph("verify", database, "-O2", "--policy", "release", "--verbose")
    assert warm["stats"]["query_executions"] == 0 and warm["checked"] == 7
    fresh = graph("verify", database, "-O2", "--policy", "release", "--verbose", "--no-cache")
    assert fresh["results"] == warm["results"]
    assert fresh["stats"]["test_executions"] == 10
    for flags in (["-O2"], []):
        target = root / ("telemetry" + "".join(flags))
        built = graph("build", database, *flags, "--policy", "release", "--exe", target)
        assert built["units"] == 7 and built["entry"] == uid(MAIN)
        if flags:
            assert built["stats"]["query_executions"] == 0
        for data, threshold in inputs():
            expected = reference(data, threshold)
            actual = json.loads(native(target, threshold, data=data))
            assert actual == expected, (data[:120], actual, expected)
            result = graph("run", database, *flags, "--stdin", "--", str(threshold), data=data)
            assert result["result"] == expected, (data[:120], result, expected)
            assert result["stats"]["compilation_executions"] == 0

    # Change an implementation behind an unchanged ABI. The exact call closure
    # determines which empirical results are sensitive to this edit.
    with Client(server, database, "--structured-only", "-O2", "--policy", "release") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=uid(DIGIT), body=["and", ["ge", ["arg", 0], 48],
                                                    ["lt", ["arg", 0], 58]])
        checks = call("verify", tx=tx, verbose=True)
        queries = checks["stats"]["queries"]
        assert queries["compile"]["nodes"] == queries["reproduce"]["nodes"] == [uid(DIGIT)]
        assert queries["verify_contract"]["nodes"] == [uid(21)]
        assert set(queries["run_test"]["nodes"]) == {uid(n) for n in (11, 12, 15, 17, 18)}
        assert call("commit", tx=tx)["stats"]["query_executions"] == 0
    assert graph("verify", database, "-O2", "--policy", "release")["stats"]["query_executions"] == 0

    # Discover and refactor only the comparison expression on an isolated branch.
    edit = extract(server, database, "alerts")
    assert edit["path"] == "/1/alerts/2/1" and edit["call_depth_bound"] == 5
    assert edit["verified"] == 22 and edit["commit_executions"] == 0
    assert set(edit["compiled"]) == set(edit["reproduced"]) == {uid(ADD), edit["helper"]}
    old_tests = {uid(n) for n in range(11, 21)}
    assert len(edit["tests"]) == 7
    assert set(edit["tests"]) & old_tests == {uid(n) for n in (13, 14, 15, 17, 18, 20)}
    assert len(edit["contracts"]) == 1 and edit["contracts"][0] not in {uid(21), uid(22)}
    cmd = ["verify", database, "--branch", "alerts", "--policy", "release", "-O2", "--verbose"]
    warm = graph(*cmd)
    assert warm["stats"]["query_executions"] == 0
    assert graph(*cmd, "--no-cache")["results"] == warm["results"]
    assert graph("build", database, "-O2")["units"] == 7
    target = root / "telemetry-alerts"
    assert graph("build", database, "-O2", "--branch", "alerts", "--exe", target)["units"] == 8
    for data, threshold in inputs():
        assert json.loads(native(target, threshold, data=data)) == reference(data, threshold)
