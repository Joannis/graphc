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
    args = parser.parse_args()
    source = Path(__file__).with_suffix(".c")
    include = source.resolve().parents[2] / "include"
    with tempfile.TemporaryDirectory() as work:
        for forced in (False, True):
            executable = Path(work) / ("scalar" if forced else "default")
            flags = ["-DGRAPHC_BASE64_FORCE_SCALAR"] if forced else []
            if args.sanitize:
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            subprocess.run([args.cc, "-std=c11", "-O2", "-I", include, *flags, source,
                            "-o", executable], check=True)

            def check(name, data, expected, code=0):
                result = subprocess.run([executable, name], input=data, capture_output=True)
                assert (result.returncode, result.stdout) == (code, expected), (
                    forced, name, len(data), result.returncode, result.stderr)

            rng = random.Random(170)
            for length in (*range(100), 127, 128, 129, 511, 512, 513, 765):
                payload = rng.randbytes(length)
                encoded = base64.b64encode(payload)
                check("encode", payload, encoded)
                r = base64.b64decode(encoded, validate=True)
                check("decode", encoded, r)
            for index in range(64):
                for invalid, status in ((b"=", 3), (b"\xff", 2), (b"\n", 2), (b"_", 2)):
                    wire = b"A" * index + invalid + b"A" * (127 - index)
                    check("decode", wire, b"", status)
            for wire, code in ((b"A", 1), (b"AB==", 3), (b"AAB=", 3),
                               (b"Zg=x", 3), (b"AA-_", 2), (b"AAAA" * 60 + b"AAA!", 2)):
                check("decode", wire, b"", code)
                check("append", wire, b"prefix", code)
            check("append", b"Zg==", b"prefixf")
            check("append", b"Zm8=", b"prefix", 4)
            check("append", b"", b"prefix")


if __name__ == "__main__":
    main()
