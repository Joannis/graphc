#!/usr/bin/env python3
"""Move a verified Base64 library into a second program through GraphC."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

import base64_filter as original
from agent import RESULT, Client, contract


def uid(n):
    return f"58000000-0000-4000-8000-{n:012d}"


LIBRARY, PROOF, BREAK, MAIN, APP = map(uid, range(1, 6))
# Reserve an entire final line, including CRLF. Each 57 input bytes produce 76 digits.
MAX_INPUT = (original.CAPACITY // 78) * 57
OPTIONS = ["--structured-only", "-O2", *original.SOLVER]
SPEC = "--allow-spec-changes"


def tool(directory, *args):
    completed = subprocess.run(
        [directory / "graphc", *args], check=False, text=True, capture_output=True, timeout=90
    )
    if completed.returncode:
        raise RuntimeError(completed.stderr or completed.stdout)
    return json.loads(completed.stdout)


def export(call, tx, module, label, target, pin=None, default=False):
    signature = call("query", tx=tx, id=target, fields=["interface", "effects"])
    descriptor = {
        "target": target,
        "interface": signature["interface"],
        "effects": signature["effects"],
    }
    if pin:
        statement = call("query", tx=tx, id=pin, fields=["subject", "contract"])
        assert statement["subject"] == target
        descriptor["contracts"] = {pin: statement["revision"]}
    published = {"exports": {label: descriptor}}
    if default:
        published["entry"] = label
    call(
        "create",
        tx=tx,
        kind="module",
        id=module,
        payload={"format": "graphc.exports/1", "interface": published},
    )


def produce(directory, work):
    # The producer contains a complete unwrapped encoder. Only publish the
    # group routine, its alphabet helper and their verification obligations.
    source = work / "producer.sqlite"
    original.create(directory, source)
    with Client(directory / "graph-mcp", source, *OPTIONS, SPEC, "--policy", "release") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        call("create", tx=tx, kind="proof", id=PROOF, payload={"contract": original.GROUP_RULE})
        export(call, tx, LIBRARY, "encode_group", original.GROUP, original.GROUP_RULE)
        preview = call("component", tx=tx, module=LIBRARY)
        scope = call("verify", tx=tx, module=LIBRARY, policy="critical")
        assert scope["ok"] and preview["component"] == scope["snapshot"]
        published = call("commit", tx=tx)
    archive = tool(directory, "snapshot", "export", source, work / "group.gcs", "--module", LIBRARY)
    with tempfile.TemporaryDirectory() as secrets:
        key = Path(secrets) / "worker"
        worker = tool(directory, "cache", "keygen", key)["worker"]
        signed = tool(
            directory,
            "cache",
            "export",
            source,
            work / "cache",
            "--sign",
            key,
            "--module",
            LIBRARY,
            "--policy",
            "critical",
            "-O2",
            *original.SOLVER,
        )
    assert signed["snapshot"] == archive["snapshot"] == preview["component"]
    assert signed["source_snapshot"] == archive["source_snapshot"] == published["snapshot"]
    return {
        "archive": archive["archive"],
        "module": LIBRARY,
        "component": archive["snapshot"],
        "counts": preview["counts"],
        "manifest": signed["manifest"],
        "worker": worker,
        "records": signed["records"],
    }


def initialize(directory, db):
    # Give the destination its own tested, proven line terminator first.
    with Client(directory / "graph-mcp", db, *OPTIONS, "--policy", "critical") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        call(
            "create",
            tx=tx,
            id=BREAK,
            name="crlf",
            kind="function",
            payload={
                "interface": {"params": [], "result": "i64"},
                "effects": ["output"],
                "body": ["length", ["array", ["emit", 13], ["emit", 10]]],
            },
        )
        exact = ["and", ["eq", ["output_byte", 0], 13], ["eq", ["output_byte", 1], 10]]
        lengths = ["and", ["eq", RESULT, 2], ["eq", ["output_length"], 2]]
        call(
            "create",
            tx=tx,
            kind="contract",
            id=uid(6),
            payload=contract(BREAK, ["and", lengths, exact]),
        )
        call(
            "add_test", tx=tx, id=uid(7), subject=BREAK, args=[], expected=2, expected_output="\r\n"
        )
        return call("commit", tx=tx)


def compose(directory, work, db, pins):
    tool(
        directory,
        "cache",
        "import",
        db,
        work / "cache",
        pins["manifest"],
        "--trust",
        pins["worker"],
    )
    return tool(
        directory,
        "snapshot",
        "import",
        db,
        work / "group.gcs",
        "--expect",
        pins["archive"],
        "--compose",
        SPEC,
        "--policy",
        "critical",
        "-O2",
        *original.SOLVER,
    )


def wrapped(group):
    # local 0 is bytes written so far and local 1 is the group index.
    i = ["local", 1]
    end = ["add", i, 1]
    groups = ["div", ["add", ["input_length"], 2], 3]
    newline = ["or", ["eq", end, groups], ["eq", ["rem", end, 19], 0]]
    line = ["add", ["call", group, ["mul", i, 3]], ["if", newline, ["call", BREAK], 0]]
    body = ["fold", MAX_INPUT // 3, groups, 0, ["add", ["local", 0], line]]
    return ["assert", ["le", ["input_length"], MAX_INPUT], body]


def consume(directory, db):
    with Client(directory / "graph-mcp", db, *OPTIONS, SPEC, "--policy", "release") as agent:
        call = agent.call
        # Discover the callable UUID from the imported graph.
        binding = call("exports", name="encode_group", module=LIBRARY, verbose=True)["items"][0]
        assert binding["effects"] == ["input", "output"] and binding["contracts"]
        tx = call("begin")["tx"]
        call(
            "create",
            tx=tx,
            kind="function",
            id=MAIN,
            name="wrapped",
            payload={
                "effects": binding["effects"],
                "interface": {"params": [], "result": "i64"},
                "body": wrapped(binding["id"]),
            },
        )
        for n, (data, expected) in enumerate(
            [
                ("", ""),
                ("GraphC", "R3JhcGhD\r\n"),
                ("abc" * 19 + "x", "YWJj" * 19 + "\r\neA==\r\n"),
            ],
            10,
        ):
            call(
                "add_test",
                tx=tx,
                id=uid(n),
                subject=MAIN,
                suite="integration",
                args=[],
                input=data,
                expected=len(expected),
                expected_output=expected,
            )
        export(call, tx, APP, "encode_lines", MAIN, default=True)
        result = call("verify", tx=tx, verbose=True)
        assert call("commit", tx=tx)["ok"]
        entry = call("exports", name="encode_lines")
        sample = call(
            "execute",
            entry="encode_lines",
            expect_interface=entry["public_interface"],
            args=[],
            input="GraphC",
        )
        return {
            "snapshot": result["snapshot"],
            "entry": MAIN,
            "public_interface": entry["public_interface"],
            "compiled": result["stats"]["queries"]["compile"]["nodes"],
            "sample": sample["output"]["data"],
            "checks": result["obligations"],
            "warm_queries": call("verify")["stats"]["query_executions"],
        }


def demo(directory, work):
    pins = produce(directory, work)
    db = work / "consumer.sqlite"
    initialize(directory, db)
    merged = compose(directory, work, db, pins)
    program = consume(directory, db)
    return {
        "library": pins,
        "added": merged["added"],
        "import_queries": merged["stats"]["query_executions"],
        "application": program,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument(
        "--work", type=Path, help="new directory for both stores, archive and signed cache"
    )
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temporary:
        directory = args.work or Path(temporary) / "component"
        directory.mkdir()
        print(json.dumps(demo(args.bin, directory)))


if __name__ == "__main__":
    main()
