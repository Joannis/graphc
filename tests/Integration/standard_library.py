"""Build, install and exercise the standard library only through public interfaces."""

import argparse
import base64
import bisect
import json
import math
import os
import resource
import time
import random
import statistics
import string
import subprocess
import sys
import tempfile
from pathlib import Path

EXAMPLES = Path(__file__).resolve().parents[2] / "examples" / "stdlib"
NAMES = {
    "std." + name
    for name in (
        "collections",
        "encoding",
        "http",
        "io",
        "json",
        "math",
        "net",
        "resource",
        "string",
        "testing",
        "time",
    )
}
# Public package identities from the pre-semantic library (7898823).
ORIGINAL = {
    "std.math@1.0.0": "b7ddd0d1a62ceb965ea8abf58665df1c4cb3e90126c126390877d3efc6e59337",
    "std.time@1.0.0": "3fde724d8f4b392ff130cfd5a7713af8d1f6f5aec608e2d16a7c9850f186378e",
    "std.collections@1.0.0": "c56ceef46bc5f0778f6e767bef7d7a8360ff811c91493baa76c67b827f2e726a",
    "std.string@1.0.0": "0bbe83f2661c7ee1b97716fda6d38271be187dea07ef144f7126eb1afe6872fc",
    "std.encoding@1.0.0": "39f6e04ee8864790c61bbbc32786436fea49a7ba5bbe3cb68192c538bbda961e",
    "std.encoding@1.1.0": "29e0b28bc44714697c13d6e7ad11173045809762b605fe0af7ea1bbce890e293",
    "std.io@1.0.0": "dad500684073c631b382d576349466441b8664339a0f8dbf517f60f569a23829",
    "std.testing@1.0.0": "3dba2c606f7614456af50fee990a09f6c67dd2bf51014070964ad1f264a2249e",
    "std.json@1.0.0": "f52de0a0d73416eb5ff36bc23dc91f3ed6e5531b9204fd0f772502e971b67076",
    # Semantic packages from ef533d6. Even a new proof must use a new release.
    "std.math@2.0.0": "b68e405caef516288c256c91fbdaaac16d3f4583fbf29246a861b1557b935d0b",
    "std.time@2.0.0": "a8b883a7738c3241b910c391dfe7f8a35dc4d2bfe63af7b66e6038c5c1c54a7a",
    "std.collections@2.0.0": "dbd4ec509571344d298fae929b857678756d2f3933f375a727a9d781c2a139a2",
    "std.string@2.0.0": "46903905414f1c8186aaaeafeb74c13edfdec99bcca2f3156d96183a802a6304",
    "std.encoding@2.0.0": "c27dec0f713ac649be77663f1ca862b32bddf9149b54b8108f91a7fcdaae739e",
    "std.encoding@2.1.0": "b2d47a1e4e2381970e720ecc8ae805ed6d0be20ac0eb68158587c2df91d90d18",
    "std.io@2.0.0": "64d4b1e10b45f1dd57dc554b62e1979b883536a16cff168da73b11623619c51f",
    "std.testing@2.0.0": "e9191d3290ddea917ef9c3c26ff55c1f404b507ee5b83e3ea1d97857ea63f50f",
    "std.json@2.0.0": "736573d130aabfb7344b9cb531c55fb8bec7843a0568f83ad1c8ea6eea93aef2",
    # Multi-input proofs from 8d321a1.
    "std.collections@2.2.0": "95189939562bc035590ba3c1c371bccc5043ceea85f5bc2d43d0ee269e3b34cd",
    "std.string@2.2.0": "b6146e757b3a0eb0a345213066cfa59da3f029d1df68946842486c3612cb7cd8",
    "std.io@2.2.0": "9e62fafd5116cfa7bd1781c8783ad109a7e1975d09e2111783f31615a48d8cd1",
    "std.json@2.2.0": "a0cb8f0bc4b346cd447e14e72ff64d3166eb5f1ccbe5288cb57daaf4c94ac698",
    # Generic declarations and representative proofs from 60e3c47.
    "std.collections@2.3.0": "1484adfcb0cdabdb53e47c8de12a66798d5b5d9dac9732ea785eb9ca7216004c",
    "std.math@2.3.0": "fcca272e802e931993072a8beb34e18ddbeabaad5b47ef0ccff89438b4a2707a",
    "std.math@2.4.0": "5313f899501057864cddca3c759b3f31bc3a693859e321c4f30a2d3c914f77a0",
    "std.collections@2.4.0": "9687a174d68d58d8bc9289f56eeb99b5b9f643d60fc1e065e980a2519f0db4fc",
    "std.testing@2.4.0": "54d6bb3f75d3565a4cfe9bf8dd3b45ae189a49d0af977b6298147a7cec2a699d",
    "std.time@2.4.0": "8184425247f3a3eb62daeab2c293601ec29c4b190468064b359fc926786778ee",
    # Service actions and HTTP/1.1 wire functions.
    "std.net@2.0.0": "9c3da82a339347b7284176584178ee254b0f118d1b6c43ac214fd275d4f1f448",
    "std.http@2.0.0": "bd8199d43d0c5a8f0425857758b45f7b4e881b42b76b799043814d6f841e8563",
    # Native lifetime decisions and supervisor action validation.
    "std.resource@2.0.0": "ef139bbc3cd2af652645949e7fb55d75a9c3a311da72dce530680fe1bfc39b41",
    "std.resource@2.1.0": "e5a6c3ea9e91d7d53e15ea8cee06521676b6a1d8970b2ccfa589e0580ea5c6e4",
    # Checked hexadecimal decoding.
    "std.encoding@2.2.0": "ccc5037ea858c18f88fa7e5e3d8ee2333e25a55336d057d1e5094ebba1773f63",
    # Checked releases preserve historical identities and opaque pins.
    "std.math@3.0.0": "4e2435c8435341c5c8b3011755f9483330cb9cb362d8eb7fbcfccb15b259c997",
    "std.time@3.0.0": "ab517144a759cf122fc37c344656e0934eb1d2f78939f22ae64bafc3907ee0d5",
    "std.collections@3.0.0": "1d5a2be29561ecbcbdf960119a922ceb0babec899a2201412dd92f9c4f68e98a",
    "std.string@3.0.0": "4bdf9853b3a536fa4e968dd9ef66ea131725c04d9297a773a5386b21c0b09d38",
    "std.encoding@3.0.0": "e5c384205fa77db87407b83873e3e0498cd1b51b17b842f44679c2ab70dc2634",
    "std.io@3.0.0": "d638d3c6cd771966e1022cf07553c0ac422dcabbca78dc4a6c17fbd09d48b3cc",
    "std.testing@3.0.0": "8f3d5f597eececc8d369079cdbb67494082051499b45a1e4e1ff4abc2a3fc6bb",
    "std.json@3.0.0": "91de1da0b17e7be00caabe01582392597c0663ee8b816b2a283bce0dc4678ccc",
    "std.net@3.0.0": "f588606cc001fe7cc0e83f1362ea9be0a0631e03caeb9ac05471bff46e4f0129",
    "std.http@3.0.0": "89dfa0e6b141a374c8dacecbadb88b9a029b8ddf18b22c78cf297cf15a81142e",
    "std.resource@3.0.0": "78620ef842d6cfa30905a1290b79653561694b832c1dc87b36dae32d2e447943",
}
MIN, MAX = -(2**63), 2**63 - 1
FLAGS = ["--allow-spec-changes", "--policy", "tested", "--jobs", "2"]


def binary(data):
    return {"hex": data.hex()}


def catalog_checks(build, *, uncached):
    """Compare every release and its dependency verification independently of reuse."""
    checks = {}
    for item in build["releases"]:
        reports = {}
        for phase in ("verification", "dependencies"):
            if phase == "dependencies" and not item["manifest"]["dependencies"]:
                continue
            check = item[phase]
            stats = check["stats"]
            assert check["ok"] and check["policy"] == "tested" and check["obligations"] > 0
            assert stats["external_calls"] == 0
            if uncached:
                assert stats["query_reused"] == 0, (item["digest"], phase, stats)
                assert stats["test_executions"] > 0 and stats["compilation_executions"] > 0, stats
            reports[phase] = {k: v for k, v in check.items() if k != "stats"}
        checks[item["digest"]] = reports
    assert len(checks) == len(build["releases"]) == build["count"]
    return checks


class Client:
    def __init__(self, cli, root):
        self.cli = cli
        self.root = root
        self.db = root / "main.sqlite"
        self.ids = {}

    def command(self, *args, data=b"", error=None, raw=False):
        if not isinstance(data, bytes):
            data = json.dumps(data).encode()
        uncached_build = args[:2] == ("stdlib", "build") and "--no-cache" in args
        # Diagnostic-only process measurement. No test assertions or timeouts change.
        metrics = os.environ.get("GRAPHC_SYNTHETIC_CATALOG_METRICS") if args[:2] == ("stdlib", "build") and error is None else None
        if metrics:
            started = time.monotonic_ns()
            before = resource.getrusage(resource.RUSAGE_CHILDREN)
            status = "interrupted"
        try:
            proc = subprocess.run(
                [self.cli, *args],
                input=data,
                capture_output=True,
                check=False,
                # The serial rebuild verifies all 44 releases and their dependency
                # graphs without reuse. Leave time for the configured build in CTest.
                timeout=480 if uncached_build else 150,
            )
            if metrics:
                status = "completed" if proc.returncode == 0 else "failed"
        except subprocess.TimeoutExpired:
            if metrics:
                status = "timeout"
            raise
        finally:
            if metrics:
                try:
                    after = resource.getrusage(resource.RUSAGE_CHILDREN)
                    with open(metrics, "a") as record:
                        mode = "uncached" if uncached_build else "cached"
                        wall = (time.monotonic_ns() - started) // 1000
                        user = round((after.ru_utime - before.ru_utime) * 1000000)
                        system = round((after.ru_stime - before.ru_stime) * 1000000)
                        record.write(f"process {mode} {status} wall_us={wall} end_wall_us={time.monotonic_ns() // 1000} user_us={user} sys_us={system} children_hwm_kib={after.ru_maxrss}\n")
                except OSError:
                    pass
        assert proc.returncode == int(bool(error)), (args, proc.stderr[:1500], proc.stdout[:900])
        if error:
            assert not proc.stdout, (args, proc.stdout[:500])
            result = json.loads(proc.stderr)
            assert result["error"] == error, (args, result)
            return result
        assert not proc.stderr, proc.stderr[:1500]
        return proc.stdout if raw else json.loads(proc.stdout)

    def call(self, name, *args, error=None):
        return self.command(
            "call", self.db, "graph.execute", data={"id": self.ids[name], "args": args}, error=error
        )

    def batch(self, name, rows, expected, *flags):
        result = self.command(
            "call", self.db, "graph.execute", *flags, data={"id": self.ids[name], "inputs": rows}
        )
        assert result["stats"]["jit_links"] == 1
        assert result["results"] == expected, (
            name,
            next(
                (
                    (row, got, want)
                    for row, got, want in zip(rows, result["results"], expected)
                    if got != want
                ),
                "wrong row count",
            ),
        )
        return result

    def build_catalog(self, *, compare):
        releases = self.command("stdlib", "list")["releases"]
        if metrics := os.environ.get("GRAPHC_SYNTHETIC_CATALOG_METRICS"):
            try:
                with open(metrics, "a") as record:
                    for i, release in enumerate(releases[:44], 1):
                        manifest = release["manifest"]
                        record.write(f"label {i} {manifest['name']}@{manifest['version']}\n")
            except OSError:
                pass
        assert {lib["manifest"]["name"] for lib in releases} == NAMES
        encodings = self.command("stdlib", "list", "std.encoding")["releases"]
        assert [x["manifest"]["version"] for x in encodings] == [
            "1.0.0",
            "1.1.0",
            "2.0.0",
            "2.1.0",
            "2.2.0",
            "3.0.0",
        ]
        assert encodings[0]["exports"] == encodings[1]["exports"]
        previous, current = (release["exports"] for release in encodings[3:5])
        assert current.keys() - previous.keys() == {"hex_decode_checked"}
        assert all(current[name] == descriptor for name, descriptor in previous.items())
        encodings = encodings[2:4]
        # Implementation history can advance without changing the public
        # graph signature, capability, specification or contract pins.
        revisions = [release["exports"]["hex_value"].pop("semantic") for release in encodings]
        assert [ref.pop("version") for ref in revisions] == [1, 2]
        assert revisions[0].pop("revision") != revisions[1].pop("revision")
        assert revisions[0] == revisions[1]
        assert encodings[0]["exports"] == encodings[1]["exports"]
        assert encodings[0]["exports"]["hex_value"]["contracts"]
        self.command("stdlib", "list", "std.unknown", error="package")
        self.command("stdlib", "build", self.root / "no", "--packages", "any", error="usage")
        assert not (self.root / "no").exists()
        targets = {}
        wrappers = set()
        for lib in releases:
            version = lib["manifest"]["version"]
            if version == "3.0.0":
                assert set(lib["manifest"]["dependencies"].values()) <= {"^3.0.0"}
            for name, descriptor in lib["exports"].items():
                symbol = lib["manifest"]["name"].removeprefix("std.") + "." + name
                assert descriptor["description"] and "interface" in descriptor
                current = not version.startswith("1.")
                assert ("semantic" in descriptor) == current
                if current:
                    assert descriptor["semantic"]["subject"] == descriptor["target"]
                assert targets.setdefault(symbol, descriptor["target"]) == descriptor["target"]
                if version.startswith("2."):
                    self.ids[symbol] = descriptor["target"]
                elif version == "3.0.0" and descriptor.get("inline"):
                    assert set(descriptor["interface"]["result"]) == {"ok", "error"}
                    wrappers.add(symbol)
        assert wrappers == {"io.read_at", "io.write_at", "time.now_unix_ns"}
        assert len(set(targets.values())) == len(targets)
        catalog = self.root / "catalog"
        sources = self.root / "sources.json"
        catalog.mkdir()
        (catalog / "untrusted.gcp").write_bytes(b"not part of this source")
        built = self.command("stdlib", "build", catalog, "--config", sources, "--jobs", "2")
        assert built["count"] == len(releases) and built["config"] == json.loads(
            sources.read_text()
        )
        digests = {
            f"{r['manifest']['name']}@{r['manifest']['version']}": r["digest"]
            for r in built["releases"]
        }
        assert digests == ORIGINAL, ORIGINAL.items() ^ digests.items()
        checks = catalog_checks(built, uncached=False)
        if compare:
            # Compare parallel and serial schedules. Foreign files must stay out of the index.
            fresh = self.command("stdlib", "build", catalog, "--no-cache")
            assert fresh["index"] == built["index"]
            assert catalog_checks(fresh, uncached=True) == checks
            assert json.loads(sources.read_text()) == built["config"]
        return catalog, sources, built["config"]

    def install(self, catalog, sources, config):
        manifest = self.root / "app.json"
        manifest.write_text(
            json.dumps(
                {
                    "format": "graphc.package/1",
                    "name": "tests.standard",
                    "version": "1.0.0",
                    "dependencies": {name: "^2.0.0" for name in sorted(NAMES)},
                }
            )
        )
        install = self.command(
            "package", "install", self.db, "--manifest", manifest, "--packages", sources, *FLAGS
        )
        assert install["verification"]["stats"]["test_executions"] > 0
        assert install["verification"]["stats"]["external_calls"] == 0
        assert install["verification"]["stats"]["external_replayed"] > 0
        assert {x["name"] for x in install["changes"]} == NAMES
        assert json.loads(sources.read_text()) == config
        sources.unlink()
        catalog.rename(self.root / "offline")
        verified = self.command("verify", self.db, "--policy", "tested")
        assert verified["stats"]["test_executions"] == verified["stats"]["solver_checks"] == 0
        assert verified["checked"] == install["verification"]["checked"]
        return verified


def numeric(client, rng):
    pairs = [(MIN, -1), (MIN, MAX), (0, 0), (0, -20)]
    pairs += [(rng.randint(MIN, MAX), rng.randint(MIN, MAX)) for _ in range(80)]
    client.batch("math.gcd", pairs, [math.gcd(x, y) for x, y in pairs])
    for name, args in [
        ("checked_add", [MAX, 1]),
        ("checked_sub", [MIN, 1]),
        ("checked_mul", [MIN, -1]),
        ("checked_mul", [-1, MIN]),
        ("checked_mul", [MAX, 2]),
        ("abs", [MIN]),
        ("gcd", [MIN, 0]),
        ("clamp", [4, 5, 2]),
        ("sum", [[MAX, 1, -2]]),
        ("mean", [[]]),
        ("variance", [[]]),
    ]:
        client.call("math." + name, *args, error="assertion")
    vectors = [[rng.randrange(-20, 20) for _ in range(rng.randrange(1, 21))] for _ in range(20)]
    rows = [[xs] for xs in vectors]
    for name, operation in (("min", min), ("max", max)):
        client.batch("math." + name + "_of", rows, [operation(xs) for xs in vectors])
        client.batch("math." + name + "_index", rows, [xs.index(operation(xs)) for xs in vectors])
    for name, unit in (("seconds", 10**9), ("milliseconds", 10**6), ("microseconds", 1000)):
        lo, hi = -((-MIN) // unit), MAX // unit
        values = [lo, lo + 1, -1, 0, 1, hi - 1, hi]
        client.batch("time." + name, [[x] for x in values], [x * unit for x in values])
        for x in (lo - 1, hi + 1):
            client.call("time." + name, x, error="assertion")
    client.batch("math.sum", rows, [sum(xs) for xs in vectors])
    client.batch("math.mean", rows, [statistics.mean(xs) for xs in vectors])
    for xs in (vectors[0], vectors[-1]):
        actual = client.call("math.variance", xs)["result"]
        assert math.isclose(actual, statistics.pvariance(xs))
    ticks = [MIN, MIN + 1, -1_000_000_001, -1, 0, MAX] + [x for x, _ in pairs]
    unix = [divmod(t, 10**9) for t in ticks]
    client.batch("time.unix_seconds", [[t] for t in ticks], [s for s, _ in unix])
    client.batch("time.nanosecond", [[t] for t in ticks], [ns for _, ns in unix])
    client.batch("time.from_unix", unix, ticks)
    for args in [(0, -1), (0, 10**9), divmod(MAX + 1, 10**9), divmod(MIN - 1, 10**9)]:
        client.call("time.from_unix", *args, error="assertion")
    for name, args in [("seconds", [MAX]), ("after", [MIN, -1]), ("between", [MIN, MAX])]:
        client.call("time." + name, *args, error="assertion")
    client.batch("string.format_i64", [[t] for t in ticks], list(map(str, ticks)))
    client.batch("string.parse_i64", [[str(t)] for t in ticks], ticks)
    for bad in ["", "-", "+1", " 1", "0.", str(MAX + 1), str(MIN - 1)]:
        client.call("string.parse_i64", bad, error="assertion")


def collections(client, rng):
    vectors = [[rng.randrange(-5, 6) for _ in range(n)] for n in range(32)]
    rows = [[xs] for xs in vectors]
    client.batch("collections.is_sorted", rows, [xs == sorted(xs) for xs in vectors])
    client.batch("collections.index_of", [[xs, 1] for xs in vectors],
                 [xs.index(1) if 1 in xs else -1 for xs in vectors])
    client.batch("collections.sort", rows, [sorted(xs) for xs in vectors])
    client.batch("collections.reverse", rows, [xs[::-1] for xs in vectors])
    client.batch("collections.unique", rows, [list(dict.fromkeys(xs)) for xs in vectors])
    client.batch(
        "collections.filter_range",
        [[xs, -3, 0] for xs in vectors],
        [[x for x in xs if -3 <= x <= 0] for xs in vectors],
    )
    client.batch(
        "collections.lower_bound",
        [[sorted(xs), 2] for xs in vectors],
        [bisect.bisect_left(sorted(xs), 2) for xs in vectors],
    )
    data = [
        {"key": rng.choice(["e\u0301", "é", "a\0", "💡", ""]), "value": v}
        for xs in vectors
        for v in xs
    ]
    grouped = {}
    for pair in data:
        grouped.setdefault(pair["key"], []).append(pair["value"])
    groups = [{"key": k, "value": v} for k, v in grouped.items()]
    ordered = [{"key": k, "value": sorted(grouped[k])} for k in sorted(grouped)]
    client.batch("collections.group_by_key", [[data]], [groups])
    client.batch("collections.sort_groups", [[groups]], [ordered])
    client.call("collections.scale", [MAX], 3, error="assertion")


def checked_hex(client):
    # Exercise both positions of a pair after a valid prefix, including 00x0.
    rows, expected = [], []
    for i in range(128):
        ch = chr(i)
        for text in ("00" + ch + "0", "000" + ch):
            rows.append([text])
            if ch in string.hexdigits:
                expected.append({"status": "ok", "data": binary(bytes.fromhex(text))})
            else:
                expected.append({"status": "invalid_digit", "data": binary(b"")})
    name = "encoding.hex_decode_checked"
    warm = client.batch(name, rows, expected)
    fresh = client.batch(name, rows, expected, "--no-cache")
    assert warm["memory"] == fresh["memory"]
    assert warm["stats"]["compilation_executions"] == 0
    assert fresh["stats"]["compilation_executions"] > 0
    for value, status in [("x", "odd_length"), ("٠١", "invalid_digit"), ("Ｆ0", "invalid_digit")]:
        assert client.call(name, value)["result"] == {"status": status, "data": binary(b"")}
    example = (EXAMPLES / "checked_hex.json").read_bytes()
    report = client.command("apply", client.db, *FLAGS, data=example)
    assert report["stats"]["test_cases"] == 4


def codecs(client, rng):
    alphabet = "\0 \x7fáλ😸💡e\u0301\ud7ff\ue000\U0010ffff"
    words = ["".join(rng.choices(alphabet, k=n)) for n in range(50)]
    cases = [[text, text[n // 3 : n // 2 + 1]] for n, text in enumerate(words)]
    cases += [
        ["".join(rng.choices("abb", k=n)), "".join(rng.choices("abb", k=n % 7))] for n in range(100)
    ]
    cases += [["a" * 2048 + "b", "a" * 1000 + "b"], ["abc", "longer"]]
    client.batch("string.find", cases, [x.find(y) for x, y in cases])
    client.batch("string.starts_with", cases, [x.startswith(y) for x, y in cases])
    client.batch("string.ends_with", cases, [x.endswith(y) for x, y in cases])
    parts = [s.split("💡") for s in words]
    client.batch("string.split", [[s, ord("💡")] for s in words], parts)
    client.batch("string.join", [[xs, "💡"] for xs in parts], words)
    client.call("string.split", "x", 0xD800, error="assertion")
    client.batch("encoding.utf8_encode", [[x] for x in words], [binary(x.encode()) for x in words])
    client.batch("encoding.utf8_decode", [[binary(x.encode())] for x in words], words)
    for data in [b"\xc0\x80", b"\xed\xa0\x80", b"\x80", b"\xf4\x90\x80\x80", b"a\xe0\xa0"]:
        client.call("encoding.utf8_decode", binary(data), error="unicode")
    data = [rng.randbytes(n) for n in range(80)] + [bytes(range(256))]
    raw = [binary(x) for x in data]
    client.batch("encoding.hex_encode", [[x] for x in raw], [x.hex() for x in data])
    client.batch("encoding.hex_decode", [[x.hex().upper()] for x in data], raw)
    client.batch(
        "encoding.hex_decode_checked",
        [[x.hex()] for x in data],
        [{"status": "ok", "data": x} for x in raw],
    )
    for value in ["00xf", "00x0", "af0", "٠١", "0 "]:
        client.call("encoding.hex_decode", value, error="assertion")
    checked_hex(client)
    encoded = [base64.b64encode(x).decode() for x in data]
    client.batch("encoding.base64_encode", [[x] for x in raw], encoded)
    client.batch("encoding.base64_decode", [[x] for x in encoded], raw)
    for value in ["a", "AAA", "A===", "====", "AA=A", "AA==AA==", "AA A", "AA-_", "AB==", "AAB="]:
        client.call("encoding.base64_decode", value, error="assertion")
    return words


def documents(client, words):
    values = [
        None,
        True,
        False,
        MIN,
        MAX,
        -0.75,
        "",
        [],
        {},
        words,
        {"a": [0.0, False, None, [1, 2, {"b": "\r🦊"}]], "𝄞": {}},
        {w: w for w in words[:20]},
    ]
    rows = [
        [json.dumps(v, ensure_ascii=ascii_only, indent=2)]
        for v in values
        for ascii_only in (True, False)
    ]
    compact = [
        json.dumps(v, ensure_ascii=ascii_only, separators=(",", ":"))
        for v in values
        for ascii_only in (True, False)
    ]
    rows += [['\r\n {"a": 1e-222222, "a" : -0.0E+0 } \t']]
    compact.append('{"a":1e-222222,"a":-0.0E+0}')
    # Select a different optimization target to separate cold compilation
    # from the ordinary package installation's test observations.
    cold = client.batch("json.compact", rows, compact, "-O2")
    warm = client.batch("json.compact", rows, compact, "-O2")
    fresh = client.batch("json.compact", rows, compact, "-O2", "--no-cache")
    assert cold["memory"] == warm["memory"] == fresh["memory"]
    assert cold["stats"]["compilation_executions"] == fresh["stats"]["compilation_executions"] > 0
    assert warm["stats"]["compilation_executions"] == 0
    client.batch("json.parse_string", [[json.dumps(w)] for w in words], words)
    quoted = [json.dumps(w, ensure_ascii=False) for w in words]
    client.batch("json.quote", [[w] for w in words], quoted)
    client.batch("json.serialize_strings", [[words]], ["[" + ",".join(quoted) + "]"])
    tokens = client.call("json.parse", ' {"🐈": [-17]} ')["result"]
    assert [(t["kind"], t["depth"], t["start"], t["end"]) for t in tokens] == [
        ("object_open", 0, 1, 2),
        ("string", 1, 2, 5),
        ("colon", 1, 5, 6),
        ("array_open", 1, 7, 8),
        ("number", 2, 8, 11),
        ("array_close", 1, 11, 12),
        ("object_close", 0, 12, 13),
    ]
    deep = "[" * 256 + "]" * 256
    assert client.call("json.compact", deep)["result"] == deep
    fragments = [json.dumps(v, ensure_ascii=False, indent=1) for v in values]
    packed = client.call("json.array_from_json", fragments)["result"]
    assert json.loads(packed) == values
    items = [[packed, i] for i in range(len(values))]
    client.batch("json.element", items, compact[1::2])
    fields = [{"key": k, "value": v} for k, v in zip(words, fragments)]
    obj = client.call("json.object_from_json", fields)["result"]
    assert json.loads(obj) == dict(zip(words, values))
    client.batch("json.member", [[obj, row["key"]] for row in fields], compact[1::2])
    assert client.call("json.member", '{"\\u03b1": [ 1 ], "α": 2}', "α")["result"] == "[ 1 ]"
    client.batch("json.parse_i64", [["-0"], [str(MIN)], [str(MAX)]], [0, MIN, MAX])
    for symbol, args in [
        ("member", ["{}", "missing"]),
        ("member", ["[]", "a"]),
        ("element", ["[]", 0]),
        ("element", ["[0,1]", -1]),
        ("element", ["[0,1]", 2]),
        ("parse_bool", ["null"]),
        ("parse_i64", ["01"]),
        ("parse_i64", ["-1.0"]),
        ("array_from_json", [["1,2"]]),
        ("array_from_json", [[deep]]),
        ("object_from_json", [[{"key": "x", "value": '1,"y":2'}]]),
    ]:
        client.call("json." + symbol, *args, error="assertion")
    client.call("json.parse", '"\\uDDFF"', error="unicode")
    for bad in [
        "",
        " ",
        "[] []",
        "[,]",
        "[1,]",
        "[1 2]",
        '{"x":}',
        '{"x",1}',
        '{"x":true,}',
        "{a:1}",
        "[}",
        '{"x":1]',
        "[",
        "null]",
        "[]:",
        "false null",
        "+2",
        "01",
        "-01",
        "1.",
        "1e",
        "1e+",
        "1.e5",
        ".2",
        "00",
        "--2",
        "NaN",
        "Infinity",
        "True",
        "truee",
        "nu",
        '"\\uD800"',
        '"\\u00ff\\x"',
        '"\x00"',
        '"a\n"',
        '"a\\',
        '"quoted"0',
        "[" + deep + "]",
    ]:
        client.call("json.parse", bad, error="assertion")


def services(client):
    root, db = client.root, client.db
    src = root / "input.bin"
    dst = root / "output.bin"
    grants = root / "grants.json"
    payload = bytes(range(96)) + b"\x00\xff"
    src.write_bytes(payload)
    dst.write_bytes(b"init")
    grants.write_bytes(
        subprocess.check_output(
            [sys.executable, EXAMPLES / "provider.py", "--legacy", "--read", src, "--write", dst, "--clock"]
        )
    )
    for symbol, args, expected, calls in (
        ("io.read_at", [4, 105], binary(payload[4:]), 3),
        ("io.write_at", [4, binary(payload)], len(payload), 4),
        ("time.now_unix_ns", [], None, 1),
    ):
        run = ["run", db, "--root", client.ids[symbol]]
        argv = ["--", *map(json.dumps, args)]
        client.command(*run, *argv, error="capability_denied")
        record = root / (symbol + ".json")
        live = client.command(*run, "--capabilities", grants, "--record", record, *argv)
        assert live["stats"]["external_calls"] == calls
        if expected is not None:
            assert live["result"] == expected
        else:
            assert live["result"] > 0
        if symbol == "io.write_at":
            assert dst.read_bytes() == b"init" + payload
            dst.write_bytes(b"unchanged")
        if symbol == "io.read_at":
            src.unlink()
        for flags in ([], ["--no-cache"]):
            replay = client.command(*run, "--replay", record, *flags, *argv)
            assert replay["result"] == live["result"]
            assert replay["stats"]["external_calls"] == 0
            assert replay["stats"]["external_replayed"] == calls
        if symbol == "io.write_at":
            assert dst.read_bytes() == b"unchanged"
    assert (
        client.command(
            "run",
            db,
            "--root",
            client.ids["io.copy_stream"],
            "--stdin",
            "--stream",
            "--chunk-bytes",
            "17",
            "--stdout",
            "--",
            '{"hex":""}',
            data=payload,
            raw=True,
        )
        == payload
    )
    client.command(
        "run",
        db,
        "--root",
        client.ids["io.read_text"],
        "--stdin",
        data=b"\xc0\x80",
        error="unicode",
    )
    report = client.command("apply", db, *FLAGS, data=(EXAMPLES / "roundtrip.json").read_bytes())
    assert report["stats"]["test_cases"] == 257
    assert report["stats"]["external_calls"] == 0
    sample = 18
    expected = []
    for _ in range(4096):
        sample = (sample * 6364136223846793005 + 1442695040888963407 - MIN) % 2**64 + MIN
        expected.append(sample)
    assert client.call("testing.samples", 18, 4096)["result"] == expected
    client.call("testing.samples", 18, 4097, error="assertion")
    for name, args in [
        ("assert_eq", [1, 2]),
        ("assert_sorted", [[2, 1]]),
        ("assert_bytes", [binary(b"ABC"), binary(b"AB")]),
        ("assert_text", ["é", "e\u0301"]),
        ("assert_close", [0.0, 0.1, 0.01]),
    ]:
        client.call("testing." + name, *args, error="assertion")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--phase", choices=("all", "catalog", "runtime"), default="all")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        client = Client(options.bin / "graphc", Path(work))
        catalog = client.build_catalog(compare=options.phase != "runtime")
        if options.phase == "catalog":
            print(f"Verified {len(ORIGINAL)} releases with and without caching")
            return
        verified = client.install(*catalog)
        rng = random.Random(27317)
        numeric(client, rng)
        collections(client, rng)
        words = codecs(client, rng)
        documents(client, words)
        services(client)
        print(
            json.dumps(
                {
                    "packages": len(NAMES),
                    "exports": len(client.ids),
                    "functions": verified["checked"],
                    "obligations": verified["obligations"],
                }
            )
        )


if __name__ == "__main__":
    main()
