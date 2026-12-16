#!/usr/bin/env python3
"""Compute the Adler-32 checksum of a Base64 encoding in two GraphC workers."""

import argparse
import json
import sys
import tempfile
from pathlib import Path

import base64_filter as encoder
from agent import Client


def pipeline(binary, database, data):
    if len(data) > encoder.MAX_INPUT:
        raise ValueError("Base64 input exceeds 12 MiB")
    checks = json.loads(Path(__file__).with_name("adler32.json").read_text())["changes"]
    checksum = checks[0]["args"]["id"]
    with Client(
        binary / "graph-mcp",
        database,
        "--structured-only",
        "-O2",
        "--timeout-ms",
        "30000",
        "--policy",
        "release",
        *encoder.SOLVER,
    ) as client:
        call = client.call
        head = call("history", limit=1)["head"]
        if call("search", snapshot=head, limit=1)["total"] == 0:
            tx = call("begin")["tx"]
            call("batch", tx=tx, changes=[*encoder.changes(), *checks])
            report = call("commit", tx=tx)
            head = report["committed"]
        else:
            report = call("verify", snapshot=head)
        source = client.upload(data)
        encoded = call("execute", snapshot=head, id=encoder.MAIN, args=[], input_digest=source)
        # Reuse the full output through a session reference. The initial
        # response contains at most a 4 KiB preview, even for a 16 MiB result.
        output = encoded["output"]
        forwarded = call("input", output_digest=output["digest"])
        result = call(
            "execute", snapshot=head, id=checksum, args=[], input_digest=forwarded["digest"]
        )
        return {
            "snapshot": report["snapshot"],
            "input_bytes": len(data),
            "encoded_bytes": output["bytes"],
            "encoded_digest": output["digest"],
            "encoded_adler32": result["result"],
            "checks": report["obligations"],
            "verification_queries": report["stats"]["query_executions"],
            "compilations": sum(
                row["stats"]["compilation_executions"] for row in (report, encoded, result)
            ),
            "worker_links": encoded["stats"]["jit_links"] + result["stats"]["jit_links"],
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--db", type=Path, help="empty store or a previous run of this example")
    args = parser.parse_args()
    data = sys.stdin.buffer.read(encoder.MAX_INPUT + 1)
    if len(data) > encoder.MAX_INPUT:
        parser.error("input exceeds 12 MiB")
    with tempfile.TemporaryDirectory() as work:
        result = pipeline(args.bin, args.db or Path(work) / "pipeline.sqlite", data)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
