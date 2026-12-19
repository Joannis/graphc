#!/usr/bin/env python3
"""Build a local graph package and a standalone consumer of its SQLite bindings."""

import argparse
import hashlib
import json
import subprocess
from pathlib import Path
from uuid import NAMESPACE_URL, uuid5

HERE = Path(__file__).resolve().parent
MANIFEST = json.loads((HERE / "package.json").read_text())
OPERATIONS = MANIFEST["native"]["operations"]
CAPS = {name: op["interface"] for name, op in OPERATIONS.items()}
RESULT = CAPS["sqlite.get"]["result"]
HANDLE = {"generation": 1, "nonce": 51}
GRANTS = [word for name in CAPS for word in ("--grant", name)]


def identity(name):
    return str(uuid5(NAMESPACE_URL, "graphc:example.sqlite/" + name))


def recording(caps, rows):
    return {
        "format": "graphc.replay/1",
        "capabilities": caps,
        "calls": [
            {"case": 0, "name": op, "args": args, "result": value} for op, args, value in rows
        ],
    }


def create(name, signature, body):
    return {
        "op": "graph.create",
        "args": {
            "id": identity(name),
            "name": name,
            "kind": "function",
            "payload": {**signature, "body": body},
        },
    }


def test(name, args, expected, replay, *, case=""):
    return {
        "op": "graph.add_test",
        "args": {
            "id": identity("test." + name + case),
            "subject": identity(name),
            "args": args,
            "expected": expected,
            "replay": replay,
        },
    }


def record(kind, tag, name, **fields):
    # Independent records let an agent retrieve the contract or replay
    # evidence without fetching an implementation or the adapter.
    return {
        "op": "graph.create",
        "args": {
            "id": identity(tag + "." + name),
            "kind": kind,
            "payload": {"format": f"graphc.{tag}/1", **fields},
        },
    }


def describe(name, signature):
    subject = identity(name)
    descriptions = {
        "sqlite.open": "Create a private in-memory key-value database.",
        "sqlite.put": "Store a signed integer by key or report a statement error.",
        "sqlite.get": "Read an integer by key, distinguishing an absent row from a query failure.",
        "sqlite.close": "Retire a private database handle. A failed close returns false.",
    }
    return [
        record(
            "interface",
            "capability",
            name,
            key=name,
            version=2,
            description=descriptions[name],
            terms=["SQL", "database", "integer"],
        ),
        record(
            "interface",
            "specification",
            name,
            capability=identity("capability." + name),
            version=2,
            signature=signature,
            requires=True,
            ensures=None,
            properties=[],
        ),
        record(
            "environment",
            "evidence",
            name,
            subject=subject,
            obligations=[identity("test." + name)],
            challenges=[],
        ),
        record(
            "operation",
            "implementation",
            name,
            subject=subject,
            version=2,
            capability=identity("capability." + name),
            specification=identity("specification." + name),
            evidence=identity("evidence." + name),
            applicability=identity("applicability.sqlite"),
            strategy="linked",
        ),
    ]


def package_graph():
    # The package only declares typed operations. Replay tests need no C object or live grant.
    samples = {
        "sqlite.open": ([], HANDLE),
        "sqlite.put": ([HANDLE, 7, 42], {"ok": "stored"}),
        "sqlite.get": ([HANDLE, 7], {"ok": 42}),
        "sqlite.close": ([HANDLE], True),
    }
    native = MANIFEST["native"]
    exports = {}
    changes = [
        record(
            "effect",
            "applicability",
            "sqlite",
            targets=native["targets"],
            features=[],
            limitations=["Handles expire after one command or service step."],
            estimates={},
            constraints={},
            numeric="graphc_exact",
            external=native,
        )
    ]
    for name, interface in CAPS.items():
        caps = {name: interface}
        signature = {"interface": interface, "effects": [], "capabilities": caps}
        operands = [["arg", i] for i in range(len(interface["params"]))]
        if name == "sqlite.close":
            signature["failure"] = "false"
        wrapper = {**signature, "inline": True}
        changes.append(create(name, wrapper, ["external", name, *operands]))
        arguments, result = samples[name]
        changes.append(test(name, arguments, result, recording(caps, [(name, arguments, result)])))
        changes.extend(describe(name, signature))
        exports[name.split(".")[1]] = {"target": identity(name), **signature}
    changes.append(
        {
            "op": "graph.create",
            "args": {
                "id": MANIFEST["module"],
                "kind": "module",
                "payload": {"format": "graphc.exports/1", "interface": {"exports": exports}},
            },
        }
    )
    return {"changes": changes}


def recovery_policy():
    """Require a single live connection and a checked read/write/close schedule."""
    start = {"kind": "DB", "state": "Open", "capacity": 1, "overflow": "reject"}
    use = {"kind": "DB", "from": "Open"}

    def operation(effect, **fields):
        return {"format": "graphc.operation/1", "effect": effect, **fields}

    return {
        "format": "graphc.obligations/1",
        "operations": {
            "sqlite.open": operation("lifecycle", start=start),
            "sqlite.put": operation("irreversible", use=use),
            "sqlite.get": operation("read", use=use),
            "sqlite.close": operation("lifecycle", use=use | {"finish": "close"}),
        },
    }


def composition_request():
    """Ask the planner to map failed writes, reads and closes to distinct integer codes."""
    handle = ["step", 0]
    key = ["literal", "i64", 7]
    return {
        "external": "native",
        "trust_external": True,
        "params": ["i64"],
        "output": {"ok": "i64", "error": "i64"},
        "evidence": ["unit"],
        "recovery": recovery_policy(),
        "steps": [
            {"args": [], "defer": {"error": 30}},
            {"args": [handle, key, ["arg", 0]], "error": 10},
            {"args": [handle, key], "error": 20},
        ],
    }


def round_trip(exports, value):
    handle = ["ref", "database"]
    close_error = ["error", "i64", ["literal", RESULT["error"], "close"]]
    return [
        "block",
        [
            "using",
            "database",
            ["call", exports["open"]],
            ["call", exports["close"], handle],
            # A failed close replaces a successful value. Preserve a prior query error.
            ["if", ["is_ok", ["outcome"]], close_error, ["outcome"]],
        ],
        ["try", "stored", ["call", exports["put"], handle, 7, value]],
        ["return", ["call", exports["get"], handle, 7]],
    ]


def transcript(value, *, write_error=None, read_error=None, closed=True):
    write = {"error": write_error} if write_error is not None else {"ok": "stored"}
    rows = [("sqlite.open", [], HANDLE), ("sqlite.put", [HANDLE, 7, value], write)]
    if write_error is None:
        read = {"error": read_error} if read_error is not None else {"ok": value}
        rows.append(("sqlite.get", [HANDLE, 7], read))
    rows.append(("sqlite.close", [HANDLE], closed))
    return recording(CAPS, rows)


def application(exports):
    signature = {
        "interface": {"params": ["i64"], "result": RESULT},
        "effects": [],
        "capabilities": CAPS,
    }
    return {
        "changes": [
            create("main", signature, round_trip(exports, ["arg", 0])),
            test("main", [42], {"ok": 42}, transcript(42)),
            test(
                "main",
                [42],
                {"error": "step"},
                transcript(42, write_error="step", closed=False),
                case=".write",
            ),
            test(
                "main",
                [42],
                {"error": "missing"},
                transcript(42, read_error="missing"),
                case=".read",
            ),
            test("main", [42], {"error": "close"}, transcript(42, closed=False), case=".close"),
        ]
    }


def graph(cli, *args, data=None):
    command = [cli, *args]
    p = subprocess.run(
        command,
        input=json.dumps(data) if data else "",
        capture_output=True,
        text=True,
        timeout=120,
        check=False,
    )
    if p.returncode:
        raise RuntimeError(f"{command} failed with {p.stderr or p.stdout}")
    return json.loads(p.stdout)


def adapter(cc, source, output):
    subprocess.run(
        [
            cc,
            "-std=c11",
            "-O2",
            "-fPIC",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            HERE.parents[1] / "include",
            "-c",
            source,
            "-o",
            output,
        ],
        check=True,
        timeout=60,
    )
    return {
        "object": str(output.resolve()),
        "sha256": hashlib.sha256(output.read_bytes()).hexdigest(),
    }


def build(cli, cc, work):
    work.mkdir()
    library, app = work / "package.sqlite", work / "app.sqlite"
    store, sources, lock = work / "packages", work / "sources.json", work / "graphc.lock"
    root = work / "app.json"
    root.write_text(
        json.dumps(
            {
                "format": "graphc.package/1",
                "name": "example.app",
                "version": "1.0.0",
                "dependencies": {"example.sqlite": "^2.0.0"},
            }
        )
    )
    tested = ["--policy", "tested"]
    spec = ["--allow-spec-changes", *tested]
    graph(cli, "apply", library, *spec, data=package_graph())
    package = graph(
        cli,
        "package",
        "pack",
        library,
        "--manifest",
        HERE / "package.json",
        "--store",
        store,
        *tested,
    )["release"]
    graph(cli, "package", "index", store, "--config", sources)
    graph(cli, "package", "resolve", "--packages", sources, "--manifest", root, "--out", lock)
    graph(cli, "package", "install", app, "--packages", sources, "--locked", lock, *spec)
    selected = graph(cli, "call", app, "graph.packages", data={"name": "example.sqlite"})["items"][
        0
    ]
    graph(cli, "apply", app, *spec, data=application(selected["exports"]))
    # Operator-controlled inputs stay outside the package and GraphC database.
    binding = {
        "package": MANIFEST["name"],
        "digest": package["digest"],
        **adapter(cc, HERE / "adapter.c", work / "adapter.o"),
        "libraries": ["sqlite3"],
        "library_dirs": [],
        "grants": dict.fromkeys(CAPS, 1),
    }
    config = {
        "format": "graphc.resource-links/1",
        "transport": None,
        "protocols": {},
        "target": graph(cli, "version")["target"],
        "max_resources": 1,
        "bindings": {"kv": binding},
    }
    path, exe = work / "links.json", work / "lookup"
    path.write_text(json.dumps(config, indent=2) + "\n")
    linked = graph(cli, "build", app, "--native", path, "--exe", exe, *tested)
    (work / "resolution.json").write_text(json.dumps(linked["native"], indent=2) + "\n")
    return linked


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=HERE.parents[1] / "build/dev")
    parser.add_argument("--cc", default="cc")
    parser.add_argument("work", type=Path, help="new directory for the example")
    args = parser.parse_args()
    linked = build(args.bin / "graphc", args.cc, args.work)
    print(
        json.dumps(
            {
                "native": linked["native"]["digest"],
                "run": [str(args.work / "lookup"), *GRANTS, "42"],
            }
        )
    )


if __name__ == "__main__":
    main()
