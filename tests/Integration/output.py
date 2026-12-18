"""Exercise output fixtures, paging, native callers and raw byte streams."""

import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

cli, server, examples, cc, cxx = sys.argv[1:]
sys.path.insert(0, examples)
from agent import ARG, Client, function


def graph(*args, data=b"", status=0, raw=False):
    p = subprocess.run([cli, *args], input=data, capture_output=True, timeout=40, check=False)
    assert p.returncode == status, (p.returncode, p.stdout[:150], p.stderr[:250])
    assert not (p.stdout if status else p.stderr), (p.stdout[:200], p.stderr[:200])
    return p.stdout if raw else json.loads(p.stderr if status else p.stdout)


def writer(body, reads=False):
    return {**function(body), "effects": (["input"] if reads else []) + ["output"]}


def decode(page):
    data = page["data"]
    return data.encode() if isinstance(data, str) else bytes.fromhex(data["hex"])


def read(call, first):
    data = bytearray()
    page = first
    while True:
        assert page["digest"] == first["digest"] and page["offset"] == len(data)
        data += decode(page)
        if "next" not in page:
            break
        assert page["next"] == len(data)
        page = call("output", digest=first["digest"], offset=len(data))
    assert len(data) == first["bytes"]
    return data


def seed(db):
    with Client(server, db, "--structured-only", "--allow-spec-changes") as client:
        call = client.call
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, kind="function", name="put", payload=writer(["emit", ARG]))["id"]
        call(
            "create",
            tx=tx,
            kind="function",
            name="partial",
            payload=writer(["let", ["emit", 65], ["emit", ARG]]),
        )
        call("create", tx=tx, kind="function", name="pure", payload=function(ARG))
        byte = ["bit_xor", ["byte", ["local", 1]], ARG]
        body = ["fold", 16777216, ["input_length"], 0, ["call", fn, byte]]
        main = call("create", tx=tx, kind="function", name="main", payload=writer(body, True))["id"]
        base = {
            "subject": main,
            "suite": "integration",
            "input": {"hex": "007f80ff"},
            "args": [255],
            "expected": 0,
        }
        assert call("add_test", tx=tx, **base, error=True)["error"] == "effects"
        assert (
            call("add_test", tx=tx, **base, expected_output={"hex": "fg"}, error=True)["error"]
            == "output"
        )
        bad = call(
            "add_test",
            tx=tx,
            subject=fn,
            suite="fuzz",
            expected_output="",
            seed=1,
            cases=1,
            error=True,
        )
        assert bad["error"] == "test"
        expected = {"hex": "ff807f00"}
        test = call("add_test", tx=tx, **base, expected_output=expected)["id"]
        call("add_test", tx=tx, subject=main, input="", args=[0], expected=0, expected_output="")
        report = call("commit", tx=tx)
        assert report["stats"]["test_executions"] == 2
        assert call("query", id=test, fields=["expected_output"])["expected_output"] == expected
        cold = call("verify", verbose=True)
        assert all(
            r["details"]["output"] == r["details"]["expected_output"] for r in cold["results"]
        )
        assert cold["stats"]["query_executions"] == 0
        tx = call("begin")["tx"]
        for wrong, diff in [
            ({"hex": "ff80"}, {"offset": 2, "actual": 127, "expected": None}),
            ({"hex": "ff807f00fe"}, {"offset": 4, "actual": None, "expected": 254}),
            ("wrong", {"offset": 0, "actual": 255, "expected": 119}),
        ]:
            call("mutate", tx=tx, id=test, payload={**base, "expected_output": wrong})
            failed = call("verify", tx=tx, error=True)
            assert failed["results"][0]["details"]["output_mismatch"] == diff
            assert failed["stats"]["test_executions"] == 1
            assert failed["stats"]["compilation_executions"] == 0
            assert "committed" not in call("commit", tx=tx, error=True)
        call("abort", tx=tx)
        assert call("verify")["stats"]["query_executions"] == 0
        tx = call("begin")["tx"]
        revision = call("query", tx=tx, id=main)["revision"]
        extracted = call("extract", tx=tx, id=main, if_revision=revision, path="/4", name="step")
        assert extracted["interface"]["result"] == "i64"
        assert extracted["effects"] == ["input", "output"]
        assert call("verify", tx=tx)["ok"]
        call("abort", tx=tx)
        return main, fn


def pages(db, main, fn, payload):
    with Client(server, db, "--structured-only", "--jobs", "3") as client:
        call = client.call
        assert call("verify")["stats"]["query_executions"] == 0
        options = {"id": main, "input": {"hex": payload.hex()}}
        report = call("execute", **options, inputs=[[0], [1], [255], [1]])
        assert report["stats"]["jit_links"] == 1 and report["stats"]["compilation_executions"] == 0
        assert report["results"] == [payload[-1] ^ i for i in [0, 1, 255, 1]]
        outputs = report["outputs"]
        assert outputs[1] == outputs[-1]
        for mask, page in zip([0, 1, 255, 1], outputs):
            assert page["next"] == 1024
            assert read(call, page) == bytes(x ^ mask for x in payload)
        digest = outputs[0]["digest"]
        assert call("output", digest=digest, offset=len(payload))["data"] == ""
        for offset in (-1, len(payload) + 1):
            assert call("output", digest=digest, offset=offset, error=True)["error"] == "range"
        assert call("output", digest="00" * 32, error=True)["error"] == "output"
        assert call("output", digest="not a digest", error=True)["error"]
        # A window ending inside a UTF-8 character must preserve the raw bytes.
        split = "x" * 4095 + "🌲"
        text = call("execute", id=main, args=[0], input=split)["output"]
        assert "hex" in text["data"] and read(call, text) == split.encode()
        assert call("output", digest=digest, error=True)["error"] == "output"
        guard = call("execute", id=fn, inputs=[[25], [256]], error=True)
        assert guard["case"] == 1 and guard["error"] == "byte_range"
        assert "outputs" not in guard
        assert call("output", digest=text["digest"], error=True)["error"] == "output"
        stored = call("execute", id=fn, args=[65])["output"]
        assert stored["data"] == "A" and "next" not in stored
    with Client(server, db) as other:
        assert other.call("output", digest=stored["digest"], error=True)["error"] == "output"


def embedding(db, root, main, fn):
    out = root / "objects"
    graph("build", db, "--root", main, "--out", out)
    header, *units = map(json.loads, (out / "manifest.jsonl").read_text().splitlines())
    assert header["target"]["abi"] == 10
    exported = {u["id"]: u for u in units}
    assert exported[fn]["entry"].startswith("output_graphc_fn_")
    assert exported[main]["entry"].startswith("io_graphc_fn_")
    assert exported[main]["c_params"] == [
        "const uint8_t *",
        "uint64_t",
        "uint8_t *",
        "uint64_t",
        "uint64_t *",
        "int64_t",
    ]
    source = out / "host.c"
    source.write_text(f"""#include "graphc.h"
#include <stdio.h>
#include <stddef.h>
int main(int argc, char **argv) {{
  (void)argv;
  uint64_t n = 123;
  unsigned char buffer[5] = {{23,42,42,42,24}};
  const unsigned char data[3] = {{255, 0, 128}};
  if ({exported[main]["c_function"]}(NULL,0,NULL,0,&n,7) || n) return 1;
  if ({exported[fn]["c_function"]}(buffer+1,1,&n,87) != 87 || n != 1 || buffer[1] != 87) return 4;
  if ({exported[main]["c_function"]}(data,3,buffer+1,argc>1 ? 2 : 3,&n,255) != 127 || n != 3) return 5;
  if (buffer[0]!=23 || buffer[4]!=24) return 6;
  return fwrite(buffer+1,1,3,stdout) != 3;
}}
""")
    guards = out / "guard.o"
    subprocess.run([cc, "-std=c11", "-c", out / header["guards"], "-o", guards], check=True)
    for compiler, language, standard in [(cc, "c", "c11"), (cxx, "c++", "c++20")]:
        app = root / language
        subprocess.run(
            [
                compiler,
                "-x",
                language,
                "-std=" + standard,
                "-Wall",
                "-Wextra",
                "-Werror",
                source,
                "-x",
                "none",
                guards,
                *[out / u["file"] for u in units],
                "-o",
                app,
            ],
            check=True,
        )
        assert native(app, raw=True, data=b"") == b"\x00\xff\x7f"
        assert json.loads(native(app, "small", status=2)) == {
            "error": "output_limit",
            "node": fn,
            "site": 1,
        }


def composed_templates(call, entry, expected):
    """Reuse the same writer theorem at different offsets in the output."""
    proposal = call(
        "stdlib.propose",
        request={
            "subject": entry,
            "description": {
                "key": "examples.render_status",
                "description": "Render a UTF-8 build status page.",
            },
        },
    )
    assert proposal["accepted"] and proposal["proof"]["status"] == "proven", proposal
    tx = call("begin")["tx"]
    call("batch", tx=tx, changes=proposal["changes"])
    assert call("commit", tx=tx)["ok"]

    # UTF-8 bytes 147 and 151 distinguish the two status marks at page offset 114.
    def mark(i):
        return ["eq", ["output_byte", 141 * i + 114], ["if", ["arg", i], 147, 151]]

    # The request omits both the capability key and the implementation UUID.
    one = {
        "input": "bool",
        "output": "i64",
        "ensures": ["and", ["eq", ["output_length"], 141], mark(0)],
        "effects": ["output.write"],
        "evidence": ["formal_proof"],
    }
    found = call("stdlib.find", request=one)
    assert [item["subject"] for item in found["items"]] == [entry], found

    request = {
        "params": ["bool", "bool"],
        "output": "i64",
        "effects": ["output.write"],
        "evidence": ["formal_proof", "resource_analysis"],
        "steps": [{"args": [["arg", i]], "ensures": one["ensures"]} for i in range(2)],
        "ensures": [
            "and",
            ["and", ["eq", ["output_length"], 282], ["eq", ["result"], 141]],
            ["and", mark(0), mark(1)],
        ],
        "constraints": {"output_bytes": 282, "allocations": 0},
        "test": {
            "args": [True, False],
            "expected": 141,
            "expected_output": (expected[0] + expected[1]).decode(),
        },
    }
    plan = call("stdlib.compose", request=request, verbose=True)
    assert plan["status"] == "compatible" and not plan["obligations"], plan
    assert plan["compatibility_scope"] == "checked_contract", plan
    assert [s["subject"] for s in plan["steps"]] == [entry, entry]
    assert plan["resources"]["output_bytes"]["upper"] == 282
    assert [v["status"] for v in plan["evidence"]] == ["proven", "passed"]

    # The second mark depends on the second argument even when the sizes agree.
    first_again = ["eq", ["output_byte", 255], ["if", ["arg", 0], 147, 151]]
    wrong = call("stdlib.compose", request=request | {"ensures": first_again})
    assert (
        not wrong["changes"] and wrong["obligations"][0]["code"] == "unestablished_composition"
    ), wrong
    low = request | {"constraints": {"output_bytes": 281}}
    rejected = call("stdlib.compose", request=low)
    assert (
        not rejected["changes"] and rejected["obligations"][0]["code"] == "resource_bound_exceeded"
    ), rejected

    tx = call("begin")["tx"]
    batch = {"tx": tx, "changes": plan["changes"]}
    review = call("preview", **batch)
    call("batch", **batch, if_review=review["review"])
    assert call("commit", tx=tx)["ok"]
    params = [[a, b] for a in (True, False) for b in (True, False)]
    result = call("execute", id=plan["entry"], inputs=params)
    assert result["results"] == [141] * 4
    pages = [first + second for first in expected for second in expected]
    assert [read(call, page) for page in result["outputs"]] == pages
    pin = {k: plan["resolution"][k] for k in ("id", "revision")}
    replay = call("stdlib.compose", request={"resolution": pin}, verbose=True)
    assert replay["replayed"] and replay["entry"] == plan["entry"]
    assert replay["stats"]["solver_checks"] == replay["stats"]["test_executions"] == 0


def templates(root):
    db = root / "templates.sqlite"
    batch = (Path(examples) / "html.json").read_bytes()
    built = graph("apply", db, "--allow-spec-changes", "--policy", "tested", data=batch)
    assert built["ok"] and built["stats"]["test_executions"] == 2
    entry = built["refs"]["render"]
    expected = [
        item["args"]["expected_output"].encode()
        for item in json.loads(batch)["changes"]
        if item["op"] == "graph.add_test"
    ]
    for arg, page in zip(("true", "false"), expected, strict=True):
        assert graph("run", db, "--stdout", "--", arg, raw=True) == page
    with Client(server, db, "--structured-only", "--allow-spec-changes") as client:
        call = client.call
        info = call("describe", topic="function")
        assert info["max_static_text_bytes"] == 1024 * 1024 and "emit_text" in info["output"]
        assert "emit_text" in call("describe", topic="types")["static_text"]
        expressions = call("expressions", id=entry, operation="emit_text")
        assert expressions["total"] == 4
        site = expressions["items"][0]
        selected = call("expressions", id=entry, expression_id=site["expression_id"], verbose=True)
        assert selected["total"] == 1 and len(selected["body"][1]) > 64
        outcome = call("execute", id=entry, inputs=[[True], [False]])
        assert [read(call, text) for text in outcome["outputs"]] == expected
        assert outcome["results"] == [len(text) for text in expected]
        assert "memory" not in outcome
        estimate = call("stdlib.estimate_resources", id=entry)["items"][0]
        assert estimate["resources"]["output_bytes"]["upper"] == max(map(len, expected))
        assert estimate["resources"]["allocations"]["upper"] == 0
        assert estimate["resources"]["execution_steps"]["upper"] == 7
        evidence = call("stdlib.get_evidence", id=entry)["items"][0]
        assert {item["status"] for item in evidence["records"]} == {"passed", "proven"}
        for triple in (
            "x86_64-pc-linux-gnu",
            "aarch64-unknown-linux-gnu",
            "arm64-apple-macosx14.0.0",
        ):
            assert call("compile", id=entry, triple=triple)["items"][0]["size"] > 0

        # A literal is one source position. Keep $references, quoted text
        # and embedded zeros opaque even in a named batch.
        tx = call("begin")["tx"]
        long_text = ("$name" + "\x00" + '<li title="λ">🌳</li>\n') * 450
        fragment = ["emit_text", long_text]
        source = ["add", ["emit_text", "$name"], ["add", fragment, fragment]]
        changes = [
            {
                "op": "graph.create",
                "args": {"kind": "function", "id": "$name", "payload": writer(source)},
            }
        ]
        fn = call("batch", tx=tx, changes=changes)["refs"]["name"]
        ir = call("compile", id=fn, tx=tx, emit="llvm_ir")["ir"]
        assert ir.count("private constant") == 2 and "memcpy" not in ir
        outcome = call("execute", tx=tx, id=fn, args=[0])
        assert read(call, outcome["output"]) == ("$name" + 2 * long_text).encode()
        revision = call("query", tx=tx, id=fn)["revision"]
        part = call("extract", tx=tx, id=fn, path="/1", if_revision=revision, name="title")
        assert part["effects"] == ["output"]
        again = call("execute", tx=tx, id=fn, args=[0])
        assert again["output"] == outcome["output"]
        call("abort", tx=tx)
        composed_templates(call, entry, expected)


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    templates(root)
    db = root / "program.sqlite"
    main, fn = seed(db)
    payload = random.Random(277).randbytes(180011) + b"\x00\n"
    pages(db, main, fn, payload)
    for opts in ([], ["-O2"]):
        binary = root / ("native" + "".join(opts))
        graph("build", db, "--exe", binary, "--policy", "release", *opts)
        for data in (b"", b"\0\xff", bytes(range(256)), payload):
            mask = 0 if data == payload else 255
            expected = bytes(x ^ mask for x in data)
            output = graph(
                "run", db, *opts, "--stdin", "--stdout", "--", str(mask), data=data, raw=True
            )
            assert native(binary, mask, data=data, raw=True) == output == expected
            page = graph("run", db, *opts, "--stdin", "--", str(mask), data=data)["output"]
            assert decode(page) == expected[:32768] and page["bytes"] == len(expected)
        partial = root / ("partial" + "".join(opts))
        graph("build", db, "--entry", "partial", "--exe", partial, *opts)
        assert native(partial, 255, raw=True, data=b"") == b"A\xff"
        assert json.loads(native(partial, 256, status=2))["error"] == "byte_range"
        failed = graph("run", db, "--entry", "partial", "--stdout", *opts, "--", "256", status=1)
        assert failed["error"] == "byte_range" and failed["location"]["path"] == "/2"
    assert (
        graph("run", db, "--entry", "pure", "--stdout", "--", "0", status=1)["error"] == "effects"
    )
    assert graph("run", db, "--stdout", "--stdout", status=1)["error"] == "usage"
    assert graph("build", db, "--stdout", status=1)["error"] == "usage"
    denied = graph("run", db, "--stdin", "--stdout", "--policy", "critical", "--", "1", status=2)
    assert not denied["ok"]
    embedding(db, root, main, fn)
    archive = root / "bytes.gcs"
    other = root / "import.sqlite"
    graph("snapshot", "export", db, archive)
    graph("snapshot", "import", other, archive, "--policy", "release")
    assert graph("run", other, "--stdin", "--stdout", "--", "0", data=payload, raw=True) == payload
