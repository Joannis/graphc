"""Opt-in Swift bindings, from a graph to a separate Swift process."""

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from native_program import native

a, b = ["arg", 0], ["arg", 1]
point = {"record": {"in": "i32", "x": "i64", "y": "f64"}}
status = {"enum": ["idle", "case", "init", "self", "Type", "allCases"]}
shape = {"variant": {"circle": {"r": "f64"}, "empty": {}, "move": {"in": point, "self": "bool", "inout": "i8"}}}
tree = {"variant": {"leaf": {"n": "i64"}, "pair": {"left": "self", "right": "self"}}, "capacity": 7}
parsed = {"ok": point, "error": status}
halved = {"ok": "i64", "error": {"string": 5}}
state = {"record": {
    "cells": {"array": "u8", "length": 3},
    "history": {"vector": point, "capacity": 4},
    "status": status,
}}
values = {"vector": "i64"}


def node(number):
    return f"51000000-0000-4000-8000-{number:012d}"


def create(number, name, kind, payload):
    return {"op": "graph.create", "args": {
        "id": node(number), "name": name, "kind": kind, "payload": payload}}


# Export name, parameters, result, body, effects.
FUNCTIONS = [
    ("add", ["i64", "i64"], "i64", ["add", a, b], []),
    ("flip", ["bool"], "bool", ["not", a], []),
    ("mirror", [point], point,
     ["record", {"in": ["field", a, "in"], "x": ["sub", 0, ["field", a, "x"]],
                 "y": ["field", a, "y"]}], []),
    ("same_status", [status], status, a, []),
    ("same_shape", [shape], shape, a, []),
    ("same_tree", [tree], tree, a, []),
    ("same_state", [state], state, a, []),
    ("greet", [{"string": 5}], {"string": 5}, a, []),
    ("parse", ["i64"], parsed,
     ["if", ["lt", a, 0], ["error", point, ["literal", status, "case"]],
      ["ok", status, ["literal", point, {"in": 1, "x": 2, "y": 0.5}]]], []),
    ("same_parsed", [parsed], parsed, a, []),
    ("half", ["i64"], halved,
     ["if", ["eq", ["rem", a, 2], 0], ["ok", {"string": 5}, ["div", a, 2]],
      ["error", "i64", ["literal", {"string": 5}, "odd é"]]], []),
    ("divide", ["i64", "i64"], "i64", ["div", a, b], []),
    ("shout", ["string"], "string",
     ["let", ["mut", a, ["push", ["local", 0], 33]], ["move", a]], ["memory"]),
    ("total", [{"view": values}], "i64",
     ["each", a, 0, ["add", ["local", 0], ["local", 1]]], ["memory"]),
    ("append", [{"mut": values}, "i64"], "i64", ["push", a, b], ["memory"]),
    ("echo", ["i64"], "i64",
     ["let", ["emit", ["byte", a]], ["input_length"]], ["input", "output"]),
]


def program(functions, layouts=()):
    changes = [create(900 + i, name, "type", {"format": "graphc.type/1", "layout": layout})
               for i, (name, layout) in enumerate(layouts)]
    last = {json.dumps(layout): {"ref": node(900 + i)} for i, (_, layout) in enumerate(layouts)}
    first = {json.dumps(layout): {"ref": node(900 + i)}
             for i, (_, layout) in reversed(list(enumerate(layouts)))}
    exports = {}
    for i, (name, params, result, body, effects) in enumerate(functions, 1):
        interface = {"params": [first.get(json.dumps(p), p) for p in params],
                     "result": last.get(json.dumps(result), result)}
        changes.append(create(i, name + " impl", "function",
                              {"interface": interface, "effects": effects, "body": body}))
        exports[name] = {"target": node(i), "interface": {"params": params, "result": result},
                         "effects": effects}
    changes.append(create(999, "api", "module", {
        "format": "graphc.exports/1", "interface": {"exports": exports}}))
    return {"changes": changes}


CLIENT = """
import GraphCProgram

func check(_ ok: Bool, line: UInt = #line) { if !ok { fatalError("check at line \\(line)") } }
if CommandLine.arguments.count > 1 {
  switch CommandLine.arguments[1] {
  case "divide": _ = GraphC.divide(1, 0)
  case "capacity": _ = GraphC.greet("sixsix")
  case "nodes":
    var tree = GraphC.Tree.leaf(n: 0)
    for i in 0..<4 { tree = .pair(left: tree, right: .leaf(n: Int64(i))) }
    _ = GraphC.same_tree(tree)
  case "nan": _ = GraphC.same_shape(.circle(r: .nan))
  case "arena": _ = GraphC.shout(String(repeating: "x", count: 4096), memoryBytes: 512)
  default: break
  }
  fatalError("expected a guard")
}
let p = GraphC.Point(in: -7, x: 42, y: 1.5)
check(GraphC.add(40, 2) == 42 && GraphC.add(.max, 0) == .max)
check(GraphC.flip(false) && !GraphC.flip(true))
check(GraphC.mirror(p) == GraphC.Point(in: -7, x: -42, y: 1.5))
check(GraphC.Status.allCases.map(GraphC.same_status) == GraphC.Status.allCases)
for shape in [GraphC.Shape.circle(r: 2.5), .empty, .move(in: p, `inout`: -8, self_2: true)] {
  check(GraphC.same_shape(shape) == shape)
}
let tree = GraphC.Tree.pair(
  left: .pair(left: .leaf(n: 1), right: .leaf(n: -2)), right: .pair(left: .leaf(n: 3), right: .leaf(n: 4)))
check(GraphC.same_tree(tree) == tree && GraphC.same_tree(.leaf(n: 9)) == .leaf(n: 9))
let state = GraphC.SameStateFixture(cells: [1, 2, 255], history: [p, GraphC.mirror(p)], status: .case)
check(GraphC.same_state(state) == state)
for text in ["", "héllo", "\\u{1F600}ab"] { check(GraphC.greet(text) == text) }
check(GraphC.parse(1) == .success(GraphC.Point(in: 1, x: 2, y: 0.5)))
check(GraphC.parse(-1) == .failure(.case))
do { _ = try GraphC.parse(-1).get(); check(false) } catch { check(error == .case) }
check(GraphC.same_parsed(.success(p)) == .success(p) && GraphC.same_parsed(.failure(.idle)) == .failure(.idle))
check(GraphC.half(84) == .success(42) && GraphC.half(3) == .failure(GraphC.Failure("odd é")))
for _ in 0..<100 {
  check(GraphC.shout("a\\u{1F600}é", memoryBytes: 65536) == "a\\u{1F600}é!")
  check(GraphC.shout("", memoryBytes: 65536) == "!")
}
check(GraphC.total([1, 2, 39], memoryBytes: 65536) == 42 && GraphC.total([], memoryBytes: 65536) == 0)
var list: [Int64] = [1]
check(GraphC.append(&list, 41, memoryBytes: 65536) == 2 && list == [1, 41])
let echoed = GraphC.echo(2, input: [7, 8, 9], outputCapacity: 8)
check(echoed.result == 3 && echoed.output == [9])
print("ok")
"""


def execute(cwd, *words, status=0):
    p = subprocess.run([str(w) for w in words], cwd=cwd, text=True, capture_output=True,
                       timeout=600, stdin=subprocess.DEVNULL, check=False)
    assert (p.returncode == 0) == (status == 0), (words, p.stdout[-4000:], p.stderr[-4000:])
    return p.stdout + p.stderr


def main(cli, root, swift):
    def run(*words, payload=None, status=0):
        p = subprocess.run([cli, *words], text=True, capture_output=True, timeout=90, check=False,
                           input=json.dumps(payload) if payload else "")
        assert p.returncode == status, (words, p.stdout[:800], p.stderr[:800])
        return json.loads(p.stderr if status == 1 else p.stdout)

    def store(name, functions, layouts=()):
        db = root / (name + ".sqlite")
        run("apply", db, "--allow-spec-changes", payload=program(functions, layouts))
        return db

    mac = ["--target", "arm64-apple-macosx14.0.0"]
    layouts = [("point", point), ("Status", status), ("Shape", shape), ("tree", tree),
               ("same_state fixture", state), ("bad\"; name", halved),
               # One shape with two names has one declaration and an alias.
               ("Coordinate", point),
               # Names that would break qualified references.
               ("any", tree), ("GraphC", shape)]
    db = store("main", FUNCTIONS, layouts)

    # Bad selections fail before creating output.
    bad = root / "bad"
    for words, code in [
        (["--bind", "swift"], "usage"), (["--bind", "swift", "--out", bad], "usage"),
        (["--library", bad, "--bind", "cobol"], "usage"),
        (["--library", bad, "--bind", "swift,"], "usage"),
        (["--library", bad, "--bind", "swift,swift"], "usage"),
        (["--library", bad, "--bind"], "usage"),
        (["--library", bad, "--bind", "swift", "--target", "x86_64-pc-linux-gnu"], "target"),
    ]:
        assert run("build", db, *words, status=1)["error"] == code, words
        assert not bad.exists()
    for name, param in [("lookup", {"view": {"map": ["i64", "i64"]}}),
                        ("nested", {"view": {"vector": "string"}}),
                        ("boxed", {"view": {"record": {"name": "string"}}})]:
        other = store(name, [(name, [param], "i64", 1, ["memory"])])
        run("build", other, *mac, "--library", root / (name + "-c"))
        error = run("build", other, *mac, "--library", bad, "--bind", "swift", status=1)
        assert error["error"] == "bind" and "export " + name in error["message"], error
        assert not bad.exists()

    # The flag only adds. Every other file and unit record is unchanged.
    plain, package = root / "plain", root / "package"
    run("build", db, *mac, "-O2", "--library", plain)
    result = run("build", db, *mac, "-O2", "--library", package, "--bind", "swift")
    assert result["bindings"] == ["swift"]
    assert {p.name for p in package.iterdir()} == {p.name for p in plain.iterdir()} | {"swift"}
    for name in ["graphc.h", "graphc_guards.c", "graphc_memory.c"]:
        assert (plain / name).read_bytes() == (package / name).read_bytes()
    before, after = ([json.loads(line) for line in (d / "manifest.jsonl").read_text().splitlines()]
                     for d in (plain, package))
    assert before[1:] == after[1:] and "binding" not in before[0]
    binding = after[0]["binding"]
    assert after[0]["format"] == 4 and binding["format"] == "graphc.binding/1"
    assert binding["pin"].endswith("_" + after[0]["public_interface"])
    composites = {c for row in after[1:] for c in [*row["c_params"], row["c_result"]]
                  if c.startswith("graphc_t_")}
    assert composites <= set(binding["types"])
    again = root / "again"
    run("build", db, *mac, "-O2", "--no-cache", "--library", again, "--bind", "swift")

    def tree_of(directory):
        return {str(p.relative_to(directory)): p.read_bytes()
                for p in directory.rglob("*") if p.is_file()}

    assert tree_of(again) == tree_of(package)
    source = (package / "swift/GraphCProgram/Sources/GraphCProgram/GraphC.swift").read_text()
    assert "bad" not in source and "impl" not in source
    for alias in ["Point = Coordinate", "Tree = Any_2", "Shape = GraphC_2"]:
        assert "public typealias " + alias in source
    # A scoped build binds the included exports only.
    scoped = root / "scoped"
    run("build", db, *mac, "--root", node(1), "--library", scoped, "--bind", "swift")
    source = (scoped / "swift/GraphCProgram/Sources/GraphCProgram/GraphC.swift").read_text()
    assert "func add(" in source and source.count("static func") == 1
    if not swift:
        print(json.dumps({"swift": "unavailable, generated code was not compiled"}))
        return

    app = root / "app"
    (app / "Sources/App").mkdir(parents=True)
    (app / "Package.swift").write_text("""// swift-tools-version: 5.9
import PackageDescription
let package = Package(name: "App", platforms: [.macOS(.v14)],
  dependencies: [.package(path: "../package/swift/GraphCProgram")],
  targets: [.executableTarget(name: "App", dependencies: [
    .product(name: "GraphCProgram", package: "GraphCProgram")])])
""")
    (app / "Sources/App/main.swift").write_text(CLIENT)
    modes = [["-c", "debug"], ["-c", "release"]]
    for mode in modes:
        log = execute(app, *swift, "build", "--disable-sandbox", *mode)
        assert "warning:" not in log, log
        binary = Path(execute(app, *swift, "build", *mode, "--show-bin-path").strip()) / "App"
        assert native(binary) == "ok"
        for case, guard in [("divide", "division"), ("capacity", "capacity"),
                            ("nodes", "capacity"), ("nan", "numeric"), ("arena", None)]:
            if guard:
                assert json.loads(native(binary, case, status=2))["error"] == guard
            else:
                p = subprocess.run([binary, case], capture_output=True, check=False, timeout=60)
                assert p.returncode and b"expected a guard" not in p.stderr

    # Without declared layouts, shapes are named by their first use.
    anonymous = root / "anonymous"
    run("build", store("anonymous", FUNCTIONS), *mac, "--library", anonymous, "--bind", "swift")
    source = (anonymous / "swift/GraphCProgram/Sources/GraphCProgram/GraphC.swift").read_text()
    assert "public struct MirrorArgument0:" in source and "public enum ParseResultError:" in source
    execute(anonymous / "swift/GraphCProgram", *swift, "build", "--disable-sandbox")

    # Same UUIDs with another signature would link silently without the pin.
    changed = [(n, ["i64", "u64"] if n == "add" else p, r,
                a if n == "add" else body, e) for n, p, r, body, e in FUNCTIONS]
    other = root / "other"
    run("build", store("changed", changed, layouts), *mac, "-O2", "--library", other,
        "--bind", "swift")
    slice_ = package / "swift/GraphCProgram/GraphCArchive.xcframework/macos-arm64/libgraphc.a"
    for archive in [other / "libgraphc.a", plain / "libgraphc.a"]:
        shutil.copyfile(archive, slice_)
        for mode in modes:
            shutil.rmtree(app / ".build")
            assert binding["pin"] in execute(app, *swift, "build", "--disable-sandbox", *mode, status=1)
    print(json.dumps({"swift": execute(root, *swift, "--version").splitlines()[0]}))

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("cli", type=Path)
    options = parser.parse_args()
    toolchain = []
    if sys.platform == "darwin" and not subprocess.run(
            ["xcrun", "--find", "swift"], capture_output=True, check=False).returncode:
        toolchain = ["xcrun", "swift"]
    with tempfile.TemporaryDirectory() as work:
        main(options.cli.resolve(), Path(work).resolve(), toolchain)
