"""Optimized sessions reuse correct evidence after leaf edits and retain guard sites."""
import argparse
import tempfile
from pathlib import Path
from semantic_library import Client, ARG, uid

leaf, root, block = [uid(x) for x in ("runtime-leaf", "runtime-root", "runtime-block")]


def create(call, tx, key, body, effects):
    call("create", tx=tx, id=key, kind="function", payload={
        "interface": {"params": ["i64"], "result": "i64"}, "effects": effects, "body": body})


def run(binary, db, flag):
    with Client(binary, db, flag, "--structured-only") as agent:
        call = agent.call
        policy = call("describe", topic="policy")
        assert policy["runtime_profile"] == ("host" if flag == "-Ohost" else "portable")
        tx = call("begin")["tx"]
        create(call, tx, leaf, ["add", ARG, 1], [])
        create(call, tx, root, ["call", leaf, ARG], [])
        create(call, tx, block, ["length", ["array", ["emit", 65], ["emit", ARG]]], ["output"])
        for x in (2, 4, 6, 8):
            call("add_test", tx=tx, subject=root, args=[x], expected=x+1)
        call("commit", tx=tx)
        assert call("execute", id=root, args=[10])["result"] == 11
        assert call("execute", id=block, args=[66])["output"]["data"] == "AB"
        err = call("execute", id=block, args=[256], error=True)
        assert err["error"] == "byte_range" and err["location"]["path"] == "/1/2", err
        assert call("tune", id=root)["test_examples"] == 4
        assert call("tune", id=block, error=True)["error"] == "profile"
        old = call("compile", id=root)["items"]
        assert call("compile", id=root)["stats"]["compilation_executions"] == 0
        tx = call("begin")["tx"]
        # Regression fixtures stay true, a different argument changes.
        call("mutate", tx=tx, id=leaf, body=["add", ARG, ["if", ["eq", ARG, 10], 2, 1]])
        call("commit", tx=tx)
        assert call("execute", id=root, args=[10])["result"] == 12
        warm = call("compile", id=root)["items"]
        assert next(x for x in old if x["id"] == root) != next(x for x in warm if x["id"] == root)
    with Client(binary, db, flag, "--structured-only", "--no-cache") as agent:
        assert agent.call("compile", id=root)["items"] == warm
        assert agent.call("execute", id=root, args=[10])["result"] == 12


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    binary = parser.parse_args().bin.resolve() / "graph-mcp"
    with tempfile.TemporaryDirectory() as work:
        for flag in ("-O3", "-Ohost"):
            run(binary, Path(work) / (flag + ".sqlite"), flag)
