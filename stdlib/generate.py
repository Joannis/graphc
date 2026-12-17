"""Embed graph sources in the CLI. This script never executes graph code."""

import json
import sys
from pathlib import Path

from .collections import collections_package
from .encoding import encoding_package
from .json import json_package
from .numeric import math_package, time_package
from .services import io_package, testing_package
from .strings import string_package


def packages():
    # Build dependencies first. The ordinary package resolver chooses releases.
    yield math_package()
    yield time_package()
    yield collections_package()
    yield string_package()
    yield encoding_package("1.0.0")
    yield encoding_package("1.1.0")
    yield io_package()
    yield testing_package()
    yield json_package()


def main(output):
    sources = []
    for package in packages():
        data = json.dumps(package.source(), sort_keys=True, separators=(",", ":"), allow_nan=False)
        if ')GCSTD"' in data:
            raise ValueError("invalid graph source delimiter")
        sources.append(f'R"GCSTD({data})GCSTD",\n')
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("".join(sources), encoding="ascii")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
