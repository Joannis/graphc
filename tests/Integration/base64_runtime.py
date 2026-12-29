"""Compare the release-selected and scalar codecs with independent vectors."""
import argparse
import base64
from pathlib import Path
import random
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--expect-path", choices=("neon", "ssse3", "scalar", "avx2", "vbmi"))
    args = parser.parse_args()
    source = Path(__file__).with_suffix(".c")
    include = source.resolve().parents[2] / "include"
    with tempfile.TemporaryDirectory() as work:
        variants = [("default", [], args.expect_path),
                    ("scalar", ["-DGRAPHC_BASE64_FORCE_SCALAR"], "scalar")]
        for forced, flags, selected in variants:
            executable = Path(work) / forced
            if args.sanitize:
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            subprocess.run([args.cc, "-std=c11", "-O2", "-I", include, *flags, source,
                            "-o", executable], check=True)

            def check(name, data, expected, code=0):
                result = subprocess.run([executable, name], input=data, capture_output=True)
                assert (result.returncode, result.stdout) == (code, expected), (
                    forced, name, len(data), result.returncode, result.stderr)

            if forced == "default":
                tier = subprocess.check_output([executable, "paths"]).strip()
                if tier == b"vbmi":
                    variants.append(("avx2", ["-DGRAPHC_BASE64_NO_AVX512"], "avx2"))
                if tier in (b"vbmi", b"avx2"):
                    variants.append(("ssse3", ["-DGRAPHC_BASE64_NO_AVX2"], "ssse3"))
            check("domain", b"", b"")
            if selected:
                check("paths", b"", (selected + "\n").encode())
            check("maximum", b"", b"")
            check("deferred", b"", b"")
            rng = random.Random(170)
            for length in (*range(100), 127, 128, 129, 511, 512, 513, 765):
                payload = rng.randbytes(length)
                encoded = base64.b64encode(payload)
                check("encode", payload, encoded)
                r = base64.b64decode(encoded, validate=True)
                check("decode", encoded, r)
                if length in (0, 1, 2, 3, 10, 11, 12, 13, 47, 48, 49, 765):
                    check("slice", encoded, r)
                    check("wide", encoded, r)
            for index in range(64):
                for invalid, status in ((b"=", 3), (b"\xff", 2), (b"\n", 2), (b"_", 2)):
                    wire = b"A" * index + invalid + b"A" * (127 - index)
                    check("decode", wire, b"", status)
            for wire, code in ((b"A", 1), (b"AB==", 3), (b"AAB=", 3),
                               (b"Zg=x", 3), (b"AA-_", 2), (b"AAAA" * 60 + b"AAA!", 2)):
                check("decode", wire, b"", code)
                check("append", wire, b"prefix", code)
            for first, later, code in ((b"=", b"!", 3), (b"!", b"=", 2)):
                for lane in (0, 15, 16, 31, 32, 63, 64, 95):
                    wire = b"A" * lane + first + b"A" * 23 + later + b"A" * (1024 - lane - 25)
                    check("decode", wire, b"", code)
                    check("append", wire, b"prefix", code)
            # U+0141 has an ASCII 'A' low byte in a wide scalar.
            check("wide", "AAŁA".encode(), b"", 2)
            check("slice", b"!AAA", b"", 2)
            check("append", b"Zg==", b"prefixf")
            check("append", b"Zm8=", b"prefix", 4)
            check("append", b"", b"prefix")


if __name__ == "__main__":
    main()
