"""Exercise bounded, session-local binary uploads and chaining of worker outputs."""

import argparse
import base64
import json
import random
import sys
import tempfile
import zlib
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import Client
from pipeline import pipeline

batch = json.loads((examples / "adler32.json").read_text())
checksum = batch["changes"][0]["args"]["id"]
maximum = 16 * 1024**2
chunk = 256 * 1024


def run(binary, db, extended):
    with Client(binary, db, "--structured-only", "-O2", "--timeout-ms", "30000") as client:
        call = client.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, **batch)
        echo = call(
            "create",
            tx=tx,
            kind="function",
            payload={
                "interface": {"params": [], "result": "i64"},
                "effects": ["input", "output"],
                "body": ["fold", maximum, ["input_length"], 0, ["emit", ["byte", ["local", 1]]]],
            },
        )["id"]
        call("commit", tx=tx)
        info = call("describe", topic="input")
        assert info["max_bytes"] == maximum and info["max_chunk_bytes"] == chunk

        def execute(digest, **other):
            return call("execute", id=checksum, args=[], input_digest=digest, **other)

        def rejected(**args):
            return call("input", error=True, **args)["error"]

        unknown = "0" * 64
        assert execute(unknown, error=True)["error"] == "input"
        initial = client.upload(b"")
        assert execute(initial)["result"] == 1
        assert execute(initial, input="", error=True)["error"] == "field"
        for args in [
            {},
            {"data": "a"},
            {"bytes": 1},
            {"bytes": 1, "offset": 0, "data": "a"},
            {"bytes": 0, "data": "", "output_digest": unknown},
            {"bytes": 1, "data": {"file": "ignored"}},
            {"bytes": -1, "data": ""},
            {"bytes": 0, "data": "a"},
            {"bytes": maximum + 1, "data": "a"},
            {"bytes": 3, "data": ""},
            {"bytes": chunk + 1, "data": "a" * (chunk + 1)},
            {"bytes": 2, "data": {"hex": "f"}},
            {"output_digest": unknown},
            {"bytes": 2, "data": "ab", "expect_digest": unknown},
        ]:
            assert rejected(**args)
        assert execute(initial)["result"] == 1

        # Offset is measured after UTF-8/hex decoding. A rejected chunk cannot
        # advance the cursor, replace a complete input or poison a later retry.
        raw = "🌍".encode() + b"\xff\0"
        expected = call("execute", id=checksum, args=[], input={"hex": raw.hex()})
        digest = expected["input"]["digest"]
        first = call("input", bytes=6, data="🌍", expect_digest=digest)
        handle = first["upload"]
        assert first["next"] == 4 and not first["complete"] and "digest" not in first
        assert rejected(upload=handle, offset=3, data="a") == "offset"
        assert rejected(upload=handle, offset=5, data="a") == "offset"
        assert rejected(upload=handle, offset=4, data="") == "range"
        assert rejected(upload=handle, offset=4, data="abc") == "range"
        assert rejected(upload=handle, offset=4, data="a", expect_digest=unknown) == "field"
        assert rejected(upload=checksum, offset=4, data="a") == "upload"
        assert execute(digest, error=True)["error"] == "input"
        second = call("input", upload=handle, offset=4, data={"hex": "FF"})
        assert second["upload"] == handle and second["next"] == 5
        assert execute(initial)["input"]["bytes"] == 0
        complete = call("input", upload=handle, offset=5, data="\0")
        assert complete == {"bytes": 6, "digest": digest, "complete": True}
        assert rejected(upload=handle, offset=5, data="\0") == "upload"
        assert execute(initial, error=True)["error"] == "input"
        observed = execute(digest)
        assert observed["input"] == expected["input"] and observed["result"] == zlib.adler32(raw)
        assert client.upload(raw, expect_digest=digest) == digest
        superseded = call("input", bytes=2, data="a")
        mismatch = call("input", bytes=2, data="a", expect_digest=unknown)
        assert rejected(upload=superseded["upload"], offset=1, data="b") == "upload"
        assert rejected(upload=mismatch["upload"], offset=1, data="b") == "input_digest"
        assert rejected(upload=mismatch["upload"], offset=1, data="b") == "upload"
        assert execute(digest)["result"] == zlib.adler32(raw)

        # A complete request is larger than one JSON frame, even before
        # escaping the binary data as hexadecimal.
        data = random.Random(7793).randbytes(maximum if extended else 1024 * 1024 + 19)
        key = client.upload(data)
        with Client(binary, db, "--structured-only") as peer:
            assert (
                peer.call("execute", id=checksum, args=[], input_digest=key, error=True)["error"]
                == "input"
            )
        answer = execute(key)
        assert answer["input"]["bytes"] == len(data) and answer["result"] == zlib.adler32(data)
        assert answer["stats"]["compilation_executions"] == 0
        result = call("execute", id=echo, args=[], input_digest=key)
        out = result["output"]
        assert result["result"] == data[-1] and out["next"] == 4096 and out["digest"] != key
        assert rejected(output_digest=out["digest"], expect_digest=unknown) == "input_digest"
        # Transfer the entire result internally. It remains readable until the
        # next execution, while the copied input can be used repeatedly.
        client.upload(b"other")
        copied = call("input", output_digest=out["digest"], expect_digest=key)
        assert copied == {"complete": True, **answer["input"]}
        assert call("output", digest=out["digest"], offset=0)["bytes"] == len(data)
        batch_result = call("execute", id=checksum, inputs=[[]], input_digest=key)
        assert batch_result["results"] == [zlib.adler32(data)]
        assert rejected(output_digest=out["digest"]) == "output"
        assert execute(key)["result"] == answer["result"]
        assert call("verify")["stats"]["query_executions"] == 0
    with Client(binary, db, "-O2", "--structured-only") as peer:
        assert (
            peer.call("execute", id=checksum, args=[], input_digest=key, error=True)["error"]
            == "input"
        )
    print(json.dumps({"bytes": len(data), "adler32": answer["result"], "digest": key}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(args.bin / "graph-mcp", Path(work) / "upload.sqlite", args.extended)
        if args.extended:
            db = Path(work) / "pipeline.sqlite"
            for index, data in enumerate([b"GraphC", b"", bytes(range(256)) * 49152]):
                result = pipeline(args.bin, db, data)
                expected = base64.b64encode(data)
                assert result["checks"] == 21 and result["worker_links"] == 2
                assert result["encoded_bytes"] == len(expected)
                assert result["encoded_adler32"] == zlib.adler32(expected)
                if index:
                    assert result["verification_queries"] == result["compilations"] == 0
                print(json.dumps(result))
