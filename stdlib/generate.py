"""Embed graph sources in the CLI. This script never executes graph code."""

import json
import sys
from pathlib import Path

from .checked import checked_release
from .collections import collections_package
from .composition import verified_operations
from .coverage import durations, extrema, search
from .encoding import byte_base64, encoding_package
from .generics import generalize
from .http import checked_http, http_package
from .json import json_package
from .net import net_package
from .numeric import math_package, time_package
from .resources import resource_package, service_resources
from .services import io_package, testing_package
from .specializations import numeric, sorting
from .strings import string_package


def packages(*, historical=False):
    # Build dependencies first. The ordinary package resolver chooses releases.
    math = math_package()
    if not historical:
        numeric(math)
    yield math
    yield time_package()
    collections = collections_package()
    if not historical:
        sorting(collections)
    yield collections
    yield string_package()
    yield encoding_package("2.0.0")
    yield encoding_package("2.1.0")
    yield io_package()
    yield testing_package()
    yield json_package()


def historical_releases():
    # Reconstitute the original release line from the shared function bodies.
    # Do not change old obligations or imports when attaching new guarantees.
    # The acceptance test pins the digests of all nine original bundles.
    additions = {
        "std.encoding": ("u16_be_direct", "u16_be_buffered"),
        "std.io": ("page_size",),
        "std.json": ("is_whitespace", "parse_document", "validate_user"),
        "std.string": ("scalar_count",),
    }
    for package in packages(historical=True):
        manifest = package.manifest
        manifest["version"] = {"2.0.0": "1.0.0", "2.1.0": "1.1.0"}[manifest["version"]]
        manifest["dependencies"] = dict.fromkeys(manifest["dependencies"], "^1.0.0")
        for name in additions.get(package.name, ()):
            del package.functions[name]
        for name, fn in package.functions.items():
            fn.pop("semantic", None)
            if package.name == "std.time" or (
                package.name == "std.math" and name in ("checked_add", "checked_sub")
            ):
                fn.pop("contract", None)
        yield package
    yield from packages()
    for p in packages():
        if verified_operations(p):
            p.manifest["version"] = "2.2.0"
            yield p
    yield encoding_package("2.2.0")
    for p in (math_package(), collections_package()):
        if p.name == "std.math":
            numeric(p)
        else:
            sorting(p)
            verified_operations(p)
        generalize(p)
        p.manifest["version"] = "2.3.0"
        yield p

    yield net_package()
    yield http_package()
    yield resource_package()
    yield service_resources()

    for p in (math_package(), collections_package(), time_package()):
        if p.name == "std.math":
            numeric(p)
            generalize(p)
            extrema(p)
        elif p.name == "std.collections":
            sorting(p)
            verified_operations(p)
            generalize(p)
            search(p)
        else:
            durations(p)
        p.manifest["version"] = "2.4.0"
        yield p
    # assert_sorted pins the complete public is_sorted descriptor.
    testing = testing_package()
    testing.manifest["dependencies"]["std.collections"] = "^2.4.0"
    testing.manifest["version"] = "2.4.0"
    yield testing


def releases():
    yield from historical_releases()
    # Build fresh recipes so preparing 3.x can never mutate a historical
    # release retained by the caller. Keep the original dependency order.
    for package in {p.name: p for p in historical_releases()}.values():
        yield checked_release(package)

    encoding = checked_release(encoding_package("2.2.0"))
    encoding.manifest["version"] = "3.1.0"
    byte_base64(encoding)
    yield encoding

    expanded_body_limit = 10 * 1024 * 1024
    http = http_package(max_body=expanded_body_limit)
    http.manifest["version"] = "3.1.0"
    http.manifest["dependencies"] = dict.fromkeys(http.manifest["dependencies"], "^3.0.0")
    checked_http(http, max_body=expanded_body_limit)
    yield http


def main(output):
    sources = []
    for package in releases():
        data = json.dumps(package.source(), sort_keys=True, separators=(",", ":"), allow_nan=False)
        if ')GCSTD"' in data:
            raise ValueError("invalid graph source delimiter")
        # Adjacent C++ literals still form one overlong token. Keep the
        # pieces separate and join a single recipe on demand at runtime.
        pieces = [f'R"GCSTD({data[i : i + 32768]})GCSTD"sv' for i in range(0, len(data), 32768)]
        sources.append("{" + ",\n".join(pieces) + "},\n")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("".join(sources), encoding="ascii")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
