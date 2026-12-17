"""Exercise typed data, signed reuse, inspection and CRC-32 over binary input."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

from native_program import native

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client, function
from components import SPEC, export, tool
from crc32 import (
    MAIN,
    MAIN_RULE,
    MAX_INPUT,
    OPTIONS,
    SHIFT,
    SHIFT_RULE,
    TABLE,
    create,
    table,
    uid,
)


def inspect(binary, db):
    with Client(binary / "graph-mcp", db, "--structured-only", *OPTIONS) as client:
        call = client.call
        assert call("verify")["stats"]["query_executions"] == 0
        data = call("query", id=TABLE, fields=["resources"])
        values = data["resources"]
        assert values == table()["resources"]
        assert call("dependencies", id=SHIFT)["items"] == [
            {key: value for key, value in data.items() if key != "resources"} | {"via": "resources"}
        ]
        lookup = call("expressions", id=SHIFT, operation="const", target=TABLE)
        uid = lookup["items"][0]["expression_id"]
        assert lookup["items"] == [
            {"operation": "const", "target": TABLE, "type": "array", "path": "/2/1",
             "expression_id": uid}
        ]
        assert call("expressions", id=SHIFT, expression_id=uid) == lookup
        where = {"id": SHIFT, "path": "/2/1"}
        assert call("expressions", **where, verbose=True)["type"] == values["type"]
        assert call("expressions", id=SHIFT, path="/2/1/1", error=True)["error"] == "path"
        assert call("expressions", id=SHIFT, target=TABLE, operation="call")["total"] == 0
        tx = call("begin")["tx"]
        helper = call(
            "extract",
            tx=tx,
            **where,
            name="table_copy",
            if_revision=lookup["revision"],
            preview=True,
        )
        assert helper["arguments"] == [] and helper["interface"]["result"] == values["type"]
        for invalid in (
            {**table(), "format": "graphc.constant/2"},
            {**table(), "extra": False},
            {**table(), "resources": {**values, "value": [1]}},
            {**table(), "resources": {**values, "type": "bool"}},
        ):
            call("create", tx=tx, kind="constant", payload=invalid, error=True)
        call("create", tx=tx, kind="constant", payload=table(), dependencies=[], error=True)
        assert call("search", tx=tx, kind="constant")["total"] == 1
        altered = table()
        altered["resources"]["value"][0] ^= 1
        assert call("mutate", id=TABLE, tx=tx, payload=altered, error=True)["error"] == "protected"
        local = call(
            "create",
            tx=tx,
            kind="function",
            payload=function(["let", ["const", TABLE], ["at", ["local", 0], ["arg", 0]]]),
        )
        bounds = call("execute", tx=tx, id=local["id"], args=[16], error=True)
        assert bounds["error"] == "bounds" and bounds["location"]["path"] == "/2"
        touch = call("mutate", tx=tx, id=TABLE, name="display only")
        assert touch["revision"] == data["revision"]
        call("abort", tx=tx)
    return data["revision"], lookup["revision"], altered


def fault(binary, db, revision, reader, altered):
    with Client(binary / "graph-mcp", db, "--structured-only", SPEC, *OPTIONS) as client:
        call = client.call
        edit = {
            "op": "graph.mutate",
            "args": {"id": TABLE, "if_revision": revision, "payload": altered},
        }
        preview = call("preview", changes=[edit])
        impact = preview["impact"]
        assert impact["compile_candidates"] == 1 and impact["objects"]["stale"] == 1
        assert impact["evidence_invalidated"] == {"test": 9, "contract": 2, "proof": 0}
        rows = {r["id"]: r for r in preview["items"]}
        assert rows[TABLE]["possible_weakening"] and "resources" in rows[TABLE]["changes"]
        assert rows[SHIFT]["changes"] == ["constant_value"] and rows[SHIFT]["revision"] == reader
        assert MAIN not in rows
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=[edit], if_review=preview["review"])
        rejected = call("verify", tx=tx, verbose=True, error=True)
        stats = rejected["stats"]
        assert stats["queries"]["compile"]["nodes"] == [SHIFT] and stats["test_executions"] == 9
        failures = {r["obligation"]: r for r in rejected["results"]}
        assert failures[MAIN_RULE]["status"] == "unsupported"
        assert failures[SHIFT_RULE]["status"] == "disproven"
        example = failures[SHIFT_RULE]["details"]["counterexample"]
        assert example["args"] == [0] and example["actual"] == 1
        assert call("execute", tx=tx, id=SHIFT, args=example["args"])["result"] == 1
        assert call("execute", id=SHIFT, args=example["args"])["result"] == 0
        assert "committed" not in call("commit", tx=tx, error=True)
        call("mutate", tx=tx, id=TABLE, payload=table())
        assert call("commit", tx=tx)["stats"]["query_executions"] == 0


def transfer(binary, root, db):
    module = uid(30)
    with Client(binary / "graph-mcp", db, "--structured-only", SPEC, *OPTIONS) as client:
        call = client.call
        tx = call("begin")["tx"]
        export(call, tx, module, "checksum", MAIN, MAIN_RULE, default=True)
        assert call("component", tx=tx, module=module, kind="constant")["items"][0]["id"] == TABLE
        call("commit", tx=tx)
    bundle, cache, key = root / "crc.gcs", root / "cache", root / "signer"
    copy = root / "copy.sqlite"
    graph = tool(binary, "snapshot", "export", db, bundle, "--module", module)
    pin = tool(binary, "cache", "keygen", key)["worker"]
    signed = tool(binary, "cache", "export", db, cache, "--sign", key, "--module", module, *OPTIONS)
    tool(binary, "cache", "import", copy, cache, signed["manifest"], "--trust", pin)
    report = tool(
        binary,
        "snapshot",
        "import",
        copy,
        bundle,
        "--compose",
        SPEC,
        "--expect",
        graph["archive"],
        *OPTIONS,
    )
    assert report["stats"]["query_executions"] == 0 and report["snapshot"] == graph["snapshot"]
    reused = tool(binary, "verify", copy, "--verbose", *OPTIONS)
    fresh = tool(binary, "verify", copy, "--verbose", "--no-cache", *OPTIONS)
    assert reused["stats"]["query_executions"] == 0 and fresh["stats"]["query_reused"] == 0
    assert reused["results"] == fresh["results"] and fresh["ok"]
    return copy, signed["records"]


def run(binary, extended):
    rng = random.Random(1952)
    sizes = [0, 1, 2, 16, 255, 256, 257, 4097, 65536]
    if extended:
        sizes.extend([1024**2, MAX_INPUT - 1, MAX_INPUT])
    comparisons = 0
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        db = root / "crc.sqlite"
        report = create(binary, db)
        assert report["sample"] == zlib.crc32(b"123456789")
        assert report["release_checks"] == 13 and report["warm_queries"] == 0
        fault(binary, db, *inspect(binary, db))
        copy, records = transfer(binary, root, db)
        for optimization in (0, 2):
            options = ["-O2"] if optimization else []
            standalone = root / f"crc-{optimization}"
            build = tool(
                binary,
                "build",
                copy,
                "--exe",
                standalone,
                "--solver-ms",
                "20000",
                "--policy",
                "release",
                *options,
            )
            assert build["units"] == 2 and build["ok"]
            if optimization:
                assert build["stats"]["query_executions"] == 0
            for n in sizes:
                data = rng.randbytes(n)
                expected = zlib.crc32(data)
                worker = subprocess.run(
                    [binary / "graphc", "run", copy, "--stdin", "--timeout-ms", "30000", *options],
                    input=data,
                    capture_output=True,
                    check=True,
                    timeout=60,
                )
                assert json.loads(worker.stdout)["result"] == expected
                assert int(native(standalone, data=data)) == expected
                comparisons += 2
        print(
            json.dumps(
                {
                    **report,
                    "signed_records": records,
                    "comparisons": comparisons,
                    "max_bytes": max(sizes),
                }
            )
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    run(args.bin, args.extended)
