"""Interleave isolated worker samples from two GraphC builds on identical graphs."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import random
from statistics import median
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests/Integration"))
from semantic_library import Client, uid

N = 16
REPS = 16384


def expression(i, rounds):
    x = ["sub", ["at", ["arg", 0], i], ["at", ["arg", 1], N - i - 1]]
    for j in range(rounds):
        x = ["bit_xor", ["add", x, 13 + j], 91 + i + j]
    return x


def reference(row, rounds):
    values = []
    for i, (x, y) in enumerate(zip(row[0], reversed(row[1]))):
        v = x - y
        for j in range(rounds):
            v = (v + 13 + j) ^ (91 + i + j)
        values.append(v)
    return values


def run(before, after, work, flag):
    rng = random.Random(181)
    rows = [[[rng.randrange(-99999, 99999) for _ in range(N)] for _ in range(2)]
            for _ in range(8)]
    ty = {"array": "i64", "length": N}
    with ExitStack() as stack:
        agents = {}
        for label, tools in (("before", before), ("after", after)):
            agents[label] = stack.enter_context(Client(
                tools.resolve() / "graph-mcp", work / (label + ".sqlite"),
                "--allow-spec-changes", flag)).call
        for rounds in (0, 5):
            subject = uid("cpu-pack-" + str(rounds))
            body = ["array", *[expression(i, rounds) for i in range(N)]]
            sizes = {}
            for label, call in agents.items():
                tx = call("begin")["tx"]
                call("create", tx=tx, id=subject, kind="function", payload={
                    "interface": {"params": [ty, ty], "result": ty}, "effects": [], "body": body})
                assert call("commit", tx=tx)["ok"]
                sizes[label] = call("compile", id=subject)["items"][0]["size"]
                for row in rows:
                    assert call("execute", id=subject, args=row)["result"] == reference(row, rounds)
            report = agents["after"]("compile", id=subject, emit="simd")
            samples = {k: [] for k in agents}
            for repeat in range(10):
                for label in sorted(agents, reverse=bool(repeat % 2)):
                    result = agents[label]("profile", id=subject, inputs=rows,
                                           request=dict(specialize=False, repetitions=REPS))
                    obs = result["profile"]["measurements"][0]
                    if repeat:
                        samples[label].append(obs["median_ns"] / (REPS * len(rows)))
            print(json.dumps(dict(profile=flag, rounds=rounds, slots=N, object_bytes=sizes,
                                  simd=report, ns_per_call=samples,
                                  median_ns={k: median(v) for k, v in samples.items()})), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    args = parser.parse_args()
    for profile in ("-O3", "-Ohost"):
        with tempfile.TemporaryDirectory() as d:
            run(args.before, args.after, Path(d), profile)
