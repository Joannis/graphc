"""Independent reference for the streamed JSON Lines grouping acceptance test."""

import argparse
import json
import random
import subprocess
import tempfile
from pathlib import Path

example = Path(__file__).resolve().parents[2] / "examples" / "stdlib"
MiB = 1024**2


def command(cli, *args, data=None):
    child = subprocess.run([cli, *args], input=data, capture_output=True, check=False, timeout=120)
    assert not child.returncode, (args, child.stderr[:1500], child.stdout[:1500])
    return json.loads(child.stdout)


def install(cli, db):
    root = db.parent
    sources = root / "sources.json"
    built = command(cli, "stdlib", "build", root / "catalog", "--config", sources, "--jobs", "3")
    manifest = example / "report.json"
    resolved = command(cli, "package", "resolve", "--packages", sources, "--manifest", manifest)
    lock = resolved["lock"]
    # Pin a previously released *transitive* dependency in a valid lock.
    # Neither the application manifest nor its direct dependencies change.
    assert lock["packages"]["std.encoding"]["manifest"]["version"] == "2.2.0"
    old = next(
        item
        for item in built["releases"]
        if item["manifest"]["name"] == "std.encoding" and item["manifest"]["version"] == "2.0.0"
    )
    lock["packages"]["std.encoding"] = {key: old[key] for key in ("manifest", "digest")}
    pinned = root / "before.lock"
    pinned.write_text(json.dumps(lock))
    flags = ["--allow-spec-changes", "--policy", "tested", "--jobs", "3"]
    command(
        cli,
        "package",
        "install",
        db,
        "--packages",
        sources,
        "--manifest",
        manifest,
        "--locked",
        pinned,
        *flags,
    )
    app = (example / "group_jsonl.json").read_bytes()
    applied = command(cli, "apply", db, *flags, data=app)
    entry, test = applied["changes"]
    assert entry["kind"] == "function" and test["kind"] == "test"

    def read_entry():
        return command(cli, "call", db, "graph.query", "--args", json.dumps({"id": entry["id"]}))

    def upgrade():
        before = read_entry()
        assert before["revision"] == entry["revision"]
        update = [cli, "package", "update", db, "--packages", sources, *flags]
        preview = command(*update, "--preview")
        proof = preview["compatibility"]
        assert preview["changes"] == [{"name": "std.encoding", "from": "2.0.0", "to": "2.2.0"}]
        assert proof["checked"] == proof["affected"] == len(proof["comparisons"])
        assert proof["stats"]["solver_checks"] > 0
        assert proof["stats"]["test_executions"] == proof["stats"]["jit_links"] == 0
        claims = {r["export"]: r for r in proof["comparisons"]}
        assert all(r["status"] == "proven" and r["reusable"] for r in claims.values())
        assert claims["std.encoding.hex_value"]["details"]["mode"] == "exact"
        groups = claims["std.json.ingest_groups"]["details"]
        assert groups["mode"] == "storage_congruence"
        assert claims["std.encoding.hex_value"]["id"] in groups["premises"]
        fresh = command(*update, "--preview", "--no-cache")
        assert fresh["review"] == preview["review"]
        assert fresh["compatibility"]["comparisons"] == proof["comparisons"]
        assert fresh["compatibility"]["stats"]["solver_checks"] > 0
        applied = command(*update, "--if-review", preview["review"])
        assert applied["compatibility"]["comparisons"] == proof["comparisons"]
        assert applied["compatibility"]["stats"]["solver_checks"] == 0
        assert applied["committed"] and read_entry() == before
        assert command(cli, "package", "lock", db)["lock"]["root"] == lock["root"]
        return sorted(claims)

    return upgrade


def dataset(stream, extended):
    # Fixed wire sizes make the 100 MiB target exact. Every group occurs
    # throughout the stream, and the values arrive in unsorted order.
    size = (100 if extended else 4) * MiB
    count = 512 if extended else 64
    templates = []
    oracle = {}
    for i in range(count):
        prefix = f"地方/{i:04d}🦊" + ('"\0\\' if i % 31 == 0 else "")
        example = (
            json.dumps(
                {"key": prefix, "value": (-1 if i % 2 else 1) * 12345678},
                ensure_ascii=False,
                separators=(",", ":"),
            ).encode()
            + b"\n"
        )
        key = prefix + "xyz" * ((128 - len(example)) // 3) + "z" * ((128 - len(example)) % 3)
        oracle[key] = []
        text = json.dumps(key, ensure_ascii=False).encode()
        templates.append((b'{"key":' + text + b',"value":', oracle[key]))
    for n in range(size // 128):
        i = n * 179 % count
        prefix, values = templates[i]
        number = (10000000 + (n * 3241619) % 90000000) * (-1 if i % 2 else 1)
        stream.write(prefix + str(number).encode() + b"}\n")
        values.append(number)
    assert stream.tell() == size
    return b"".join(
        json.dumps(
            {"key": k, "values": sorted(oracle[k])}, ensure_ascii=False, separators=(",", ":")
        ).encode()
        + b"\n"
        for k in sorted(oracle)
    )


def test(opt, work):
    db = Path(work) / "stream.sqlite"
    cli = opt.bin / "graphc"
    upgrade = install(cli, db)

    def run(data, chunk=2 * MiB, raw=False, error=False, fresh=False, budget=9 * MiB):
        argv = [
            cli,
            "run",
            db,
            "-O2",
            "--timeout-ms",
            "60000",
            "--entry",
            "group_jsonl",
            "--stdin",
            "--stream",
            "--lines",
            "--chunk-bytes",
            str(chunk),
            "--memory-bytes",
            str(budget),
        ]
        if raw:
            argv.append("--stdout")
        if fresh:
            argv.append("--no-cache")
        data.seek(0)
        child = subprocess.run(
            [*argv, "--", "[]"], stdin=data, timeout=90, capture_output=True, check=False
        )
        if error:
            assert child.returncode and not child.stdout, (child.returncode, child.stdout[:150])
            return json.loads(child.stderr)
        assert not child.returncode and not child.stderr, (child.returncode, child.stderr)
        return child.stdout if raw else json.loads(child.stdout)

    with tempfile.TemporaryFile() as data:
        expected = dataset(data, opt.extended)
        size = data.tell()
        cold = run(data)
        assert cold["input"]["bytes"] == size
        assert (
            cold["memory"]["peak_bytes"] <= 9 * MiB and cold["memory"]["allocations"] >= size // 128
        )
        assert cold["output"]["bytes"] == len(expected)
        assert cold["stream"] == {
            "chunks": size // (2 * MiB),
            "drains": 512 if opt.extended else 64,
        }
        warm = run(data, chunk=1048573)
        fresh = run(data, fresh=True)
        for key in ("input", "output", "memory"):
            assert warm[key] == cold[key] == fresh[key], key
        assert (
            warm["stats"]["compilation_executions"] == 0
            and cold["stats"]["compilation_executions"]
            == fresh["stats"]["compilation_executions"]
            > 0
        )
        assert warm["stats"]["jit_links"] == fresh["stats"]["jit_links"] == 1
        assert run(data, raw=True) == expected
        proven = upgrade()
        after = run(data)
        assert after["snapshot"] != cold["snapshot"] and after["entry"] == cold["entry"]
        for key in ("input", "output", "memory", "stream"):
            assert after[key] == cold[key], key
        assert run(data, raw=True) == expected
        assert (
            run(data, budget=6 * MiB if opt.extended else 200000, raw=True, error=True)["error"]
            == "allocation"
        )
        print(
            json.dumps(
                {key: cold[key] for key in ("input", "memory", "stream")}
                | {
                    "output": {key: cold["output"][key] for key in ("bytes", "digest")},
                    "records": size // 128,
                    "proven_exports": proven,
                }
            )
        )
    valid = [
        ("", -999999999),
        ("😺", 0),
        ("😺", 3),
        ("😺", 2),
        ('"\0\n\\', -17),
        ("e\u0301", 17),
        ("é", 1),
        ("🥞" * 300, 123),
        ("key,with:delimiters", 2**63 - 1),
        ('","value":-4', -(2**63)),
        ("", 1),
    ]
    rng = random.Random(654321)
    chars = 'á,}{:"\\\r\t\n\b\f/\0A𝄞💡'
    keys = ["".join(rng.choices(chars, k=rng.randrange(16))) for _ in range(50)]
    valid += [(rng.choice(keys), rng.randrange(-(2**63), 2**63)) for _ in range(500)]
    with tempfile.TemporaryFile() as data:
        for i, (k, v) in enumerate(valid):
            if i:
                data.write(b"\n" if i % 2 else b"\r\n")
            fields = {"key": k, "value": v} if i % 2 else {"value": v, "key": k}
            style = [(",", ":"), (", ", ": "), (" \t, ", "\r :\t")][i % 3]
            row = json.dumps(fields, ensure_ascii=i % 4 >= 2, separators=style)
            if i % 5 == 0:
                row = "\t  {  " + row[1:-1] + "  }\t"
            data.write(row.encode())
        data.write(b'\n{"value":-0, "key":""}')
        valid.append(("", 0))
        rows = [json.loads(line) for line in run(data, 4096, raw=True).splitlines()]
        assert rows == [
            {"key": k, "values": sorted(v for name, v in valid if name == k)}
            for k in sorted({k for k, _ in valid})
        ]
    for bad in [
        b"\n",
        b'{"key":"hi","value":01}',
        b'{"value":-01,"key":"hi"}',
        b'{"key":"hi","value":-}',
        b'{"key":"hi","value":9223372036854775808}',
        b'{"value":-9223372036854775809,"key":"hi"}',
        b'{"value":+42,"key":"bad"}',
        b'{"key":"hi","value":- 2}',
        b'{"key":"hi","value":42,"value":7}',
        b'{"value":1,"key":"hi","key":"hi"}',
        b'{"value":-1,"key":"hi"}foo',
        b'{"value":-1,"key":"bad\ttab"}',
        b'{"key":"bad\rkey","value":1}',
        b'{"key":"a","value":1,}',
        b'{"key":"\xff","value":0}',
        b'{"key":"\xc0\x80","value":0}',
        b'{"key":"\\uD800","value":1}',
        b'{"value":1,"key":"\\ude00"}',
        b'{"key":"\\uk000","value":1}',
        b'{"key":"\\t\\"","value":1.0}',
        b'{"key":"bad\\g","value":2}',
        b'{"key":"a"b","value":3}',
    ]:
        with tempfile.TemporaryFile() as data:
            data.write(b'{"key":"abc","value":42}\n' + bad)
            assert run(data, 64, raw=True, error=True)["error"] in (
                "assertion",
                "unicode",
                "bounds",
            )
    with tempfile.TemporaryFile() as data:
        assert not run(data, raw=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--extended", action="store_true", help="verify the full 100 MiB dataset")
    with tempfile.TemporaryDirectory() as work:
        test(parser.parse_args(), work)
