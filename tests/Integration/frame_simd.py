"""Check CPU packing, exact lane order, tails, invalidation and conservative fallback."""
import argparse
from pathlib import Path
import random
import tempfile

from flow import create
from service import Client
from specializations import a, b, stage


def wrap(x):
    return (x + 2**63) % 2**64 - 2**63


def body(n, mode):
    def lane(i):
        x = ["at", a, i]
        y = ["at", b, i]
        if mode == "divide":
            return ["div", x, y]
        if mode == "reverse":
            return ["bit_xor", ["sub", x, ["at", b, n - 1 - i]], 91 + i]
        if mode == "broadcast":
            return ["bit_or", ["shl", x, 3], ["at", b, 0]]
        if mode == "gaps":
            return ["add", x, ["at", b, (i * 3) % n]]
        return ["bit_and", ["add", x, y], 12345]
    return ["array", *map(lane, range(n))]


def expected(mode, x, y):
    if mode == "reverse":
        return [wrap((u - v) ^ (91 + i)) for i, (u, v) in enumerate(zip(x, reversed(y)))]
    if mode == "broadcast":
        return [wrap((u << 3) | y[0]) for u in x]
    if mode == "gaps":
        return [wrap(u + y[(i * 3) % len(y)]) for i, u in enumerate(x)]
    return [(u + v) & 12345 for u, v in zip(x, y)]


def run(binary, db):
    sizes = dict(tail=9, reverse=16, broadcast=8, gaps=17, divide=4)
    changes = []
    for mode, n in sizes.items():
        ty = {"array": "i64", "length": n}
        changes.append(create(mode, [ty, ty], ty, body(n, mode), effects=[]))
    with Client(binary, db, "--allow-spec-changes", "-O3") as agent:
        ids = stage(agent.call, changes)
    for flag in ("-O2", "-O3", "-Ohost"):
        with Client(binary, db, flag) as agent:
            call = agent.call
            rng = random.Random(181)
            for mode, n in sizes.items():
                subject = ids[mode]
                report = call("compile", id=subject, emit="simd")
                warm = call("compile", id=subject, emit="simd")
                assert not warm["stats"]["compilation_executions"]
                assert report["stats"]["compilation_executions"] == 1
                obj = call("compile", id=subject)["items"][0]["object"]
                assert report["object"] == warm["object"] == obj
                assert report["format"] == "graphc.simd/1"
                if flag == "-O2":
                    assert report["selection"] == "disabled"
                elif mode in ("divide", "gaps"):
                    assert report["selection"] == "fallback", report
                else:
                    assert report["packed_lanes"] == n - n % 2, report
                    assert report["optimized_vector_ir"], report
                    if flag == "-O3":
                        assert report["max_bits"] == 128
                if mode == "divide":
                    assert call("execute", id=subject, args=[[4]*n, [2]*n])["result"] == [2]*n
                    assert call("execute", id=subject, args=[[4]*n, [0]*n], error=True)["error"]
                    continue
                for _ in range(8):
                    x, y = [[wrap(rng.getrandbits(64)) for _ in range(n)] for _ in range(2)]
                    x[:2] = [-2**63, 2**63-1]
                    actual = call("execute", id=subject, args=[x, y])["result"]
                    assert actual == expected(mode, x, y), (flag, mode, actual)
            if flag == "-O3":
                cross = call("compile", id=ids["tail"], emit="simd",
                             triple="aarch64-unknown-linux-gnu")
                assert cross["packed_lanes"] == 8 and cross["max_bits"] == 128
    with Client(binary, db, "-O3", "--allow-spec-changes") as agent:
        call = agent.call
        key = ids["tail"]
        before = call("compile", id=key, emit="simd")
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=key, body=body(9, "divide"))
        call("commit", tx=tx)
        edited = call("compile", id=key, emit="simd")
        assert edited["selection"] == "fallback" and edited["object"] != before["object"]
    with Client(binary, db, "-O3", "--no-cache") as agent:
        assert agent.call("compile", id=key, emit="simd")["object"] == edited["object"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        run(parser.parse_args().bin.resolve() / "graph-mcp", Path(work) / "simd.sqlite")
