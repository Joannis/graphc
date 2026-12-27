"""Checked chunk exchanges and publication only after a final successful drain."""

import argparse
import json
import os
import resource
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client

a, b, c = (["arg", i] for i in range(3))


def entry(name, body):
    return {
        "op": "graph.create",
        "args": {
            "kind": "function",
            "name": name,
            "id": "$" + name,
            "payload": {
                "interface": {"params": [{"mut": "bytes"}, "i64", "bool"], "result": "bool"},
                "body": body,
                "effects": ["input", "memory", "output"],
            },
        },
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    opt = parser.parse_args()
    echo = ["let", ["emit_bytes", ["input_view"]], True]
    collect = ["let", ["push", a, ["input_length"]], echo]
    flush = ["let", ["emit_bytes", a], ["lt", b, 1]]
    changes = [
        entry("echo", ["if", c, False, echo]),
        entry("store", ["if", c, flush, collect]),
        entry("late", ["if", c, ["assert", ["lt", b, 1], True], echo]),
        entry("fail", ["if", c, False, ["assert", ["lt", b, 2], echo]]),
        entry("stop", False),
    ]
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "stream.sqlite"

        def run(name, data, *flags, raw=False, error=False, output=subprocess.PIPE,
                limit_file=False):
            def restrict_file():
                signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
                resource.setrlimit(resource.RLIMIT_FSIZE, (262144, 262144))

            child = subprocess.run(
                [
                    opt.bin / "graphc",
                    "run",
                    db,
                    "-O2",
                    "--timeout-ms",
                    "30000",
                    "--entry",
                    name,
                    "--stdin",
                    "--stream",
                    *flags,
                    *(["--stdout"] if raw else []),
                    "--",
                    '{"hex":""}',
                ],
                input=data,
                check=False,
                stdout=output,
                stderr=subprocess.PIPE,
                preexec_fn=restrict_file if limit_file else None,
                timeout=60,
            )
            if error:
                assert child.returncode and not child.stdout, child
                return json.loads(child.stderr)
            assert child.returncode == 0 and not child.stderr, (child.returncode, child.stderr)
            return child.stdout if raw else json.loads(child.stdout)

        with Client(
            opt.bin / "graph-mcp", db, "--structured-only", "--timeout-ms", "30000"
        ) as agent:
            call = agent.call
            tx = call("begin")["tx"]
            plan = call("preview", tx=tx, changes=changes)
            ids = plan["refs"]
            call("stage_review", tx=tx, review=plan["review"])
            call("commit", tx=tx)
            args = {"id": ids["echo"], "args": [{"hex": ""}]}
            data = "αβγ\n" * 3000
            info = call("execute", **args, input=data, stream={"lines": True, "chunk_bytes": 1024})
            assert info["stream"] == {"chunks": 21, "drains": 1}, info
            assert info["input"]["bytes"] == info["output"]["bytes"] == len(data.encode())
            assert call("output", digest=info["output"]["digest"])["data"] == data
            ready = call("input", output_digest=info["output"]["digest"])
            assert ready["digest"] == info["input"]["digest"]
            failure = call(
                "execute",
                **args,
                input_digest=ready["digest"],
                stream={"chunk_bytes": 1024, "output_limit": 2000},
                error=True,
            )
            assert failure["error"] == "limit", failure
            assert call("output", digest=info["output"]["digest"], error=True)["error"] == "output"
            tx = call("begin")["tx"]
            parts = []
            raw = b"first\n\xff\x00\nlast"
            for fragment in (raw[:3], b"", raw[3:7], raw[7:]):
                digest = agent.upload(fragment)
                parts.append(call("fixture", tx=tx, input_digest=digest)["reference"])
            stream = {"fixtures": parts, "chunk_bytes": 6, "lines": True}
            result = call("execute", tx=tx, **args, stream=stream)
            assert result["input"]["bytes"] == len(raw) and result["stream"]["chunks"] == 3
            assert result["output"]["data"] == {"hex": raw.hex()}
            assert (
                call("execute", tx=tx, **args, stream=stream, input="conflict", error=True)["error"]
                == "arguments"
            )
            parts[-1]["digest"] = "0" * 64
            assert (
                call("execute", tx=tx, **args, stream=stream, error=True)["error"]
                == "fixture_digest"
            )
            assert (
                call("output", digest=result["output"]["digest"], error=True)["error"] == "output"
            )
            # A stream may cross the one-snapshot boundary in both directions.
            # Only the selected pages of the final result need to fit an MCP reply.
            block = bytes(range(256)) * 4096
            ref = call("fixture", tx=tx, input_digest=agent.upload(block))["reference"]
            total = 17 * len(block)
            settings = {
                "fixtures": [ref] * 17,
                "chunk_bytes": len(block),
                "input_limit": total,
                "output_limit": total,
            }
            large = call("execute", tx=tx, **args, stream=settings)
            assert large["input"]["bytes"] == large["output"]["bytes"] == total
            assert large["stream"] == {"chunks": 17, "drains": 1}
            output = large["output"]["digest"]
            offset = 16 * len(block) - 7
            page = call("output", digest=output, offset=offset)
            assert page["data"] == {"hex": (block[-7:] + block[: 32768 - 7]).hex()}
            assert page["next"] == offset + 32768
            assert call("input", output_digest=output, error=True)["error"] == "limit"
            tail = call("output", digest=output, offset=total - 7)
            assert tail["data"] == {"hex": block[-7:].hex()} and "next" not in tail
            call("abort", tx=tx)
            for bad in [
                {"chunk_bytes": 0},
                {"chunk_bytes": 16777217},
                {"input_limit": 100},
                {"other": True},
            ]:
                assert call("execute", **args, input=data, stream=bad, error=True)["error"] in (
                    "field",
                    "limit",
                )
        data = b"a\nbbbb\nccc\nz"
        flags = ("--lines", "--chunk-bytes", "6")
        expected = data + bytes([2, 5, 5]) * 2
        cold = run("store", data, *flags)
        assert cold["stream"] == {"chunks": 3, "drains": 2}
        assert cold["memory"]["peak_bytes"] == 52
        for other in (run("store", data, *flags), run("store", data, *flags, "--no-cache")):
            for field in ("input", "output", "stream", "memory"):
                assert cold[field] == other[field]
        assert run("store", data, *flags, raw=True) == expected
        assert run("store", b"123456", *flags, raw=True) == b"123456\6\6"
        assert run("echo", b"", raw=True) == b""
        assert run("echo", b"1234567", *flags, raw=True, error=True)["error"] == "limit"
        for name in ("fail", "late", "stop"):
            assert run(name, data, *flags, raw=True, error=True)["error"] == "assertion"
        assert (
            run("store", data, *flags, "--memory-bytes", "49", raw=True, error=True)["error"]
            == "allocation"
        )
        # Multibyte length encoding: 768 bytes exercises a 2-byte length field.
        # Split at a non-power-of-two chunk size (257) to stress framing.
        multi = bytes(range(256)) * 3
        assert run("echo", multi, "--chunk-bytes", "257", raw=True) == multi
        bulk = bytes(range(256)) * (17 * 4096)
        assert run("echo", bulk, "--chunk-bytes", "1048576", raw=True) == bulk
        # A failed private spool must never publish an apparently complete
        # prefix. Failure of the final sink must also reach the CLI caller.
        assert run("echo", bulk, "--no-cache", raw=True, error=True,
                   limit_file=True)["error"] == "output"
        reader, writer = os.pipe()
        os.close(reader)
        try:
            assert run("echo", data, raw=True, error=True, output=writer)["error"] == "output"
        finally:
            os.close(writer)


if __name__ == "__main__":
    main()
