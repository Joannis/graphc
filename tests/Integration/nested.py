"""Nested ownership, projections, relocation and explicit recovery through the worker."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client

a, b, c = (["arg", i] for i in range(3))
x, y, z = (["local", i] for i in range(3))
strings = {"vector": "string"}
nums = {"vector": "i64"}
row = {"record": {"label": "string", "index": "i64", "items": nums}}
rows = {"vector": row}
groups = {"map": ["string", rows]}
keys = {"set": "string"}
counts = {"map": ["string", "i64"]}
wide = {"array": "i64", "length": 63}
wide_row = {"record": {"data": wide, "label": "string"}}
split_row = {"record": {"head": "string", "middle": {"array": "i64", "length": 62}, "tail": "string"}}


def function(name, params, result, body):
    return {
        "op": "graph.create",
        "args": {
            "kind": "function",
            "name": name,
            "id": "$" + name,
            "payload": {
                "interface": {"params": params, "result": result},
                "body": body,
                "effects": ["memory"],
            },
        },
    }


def update(body):
    return ["let", ["mut", a, body], ["move", a]]


def build(call):
    make = ["record", {"label": ["move", a], "index": 42, "items": ["move", b]}]
    first = ["at", a, 0]
    entry = ["get", a, b]
    changes = [
        function("related", [row, {"view": "string"}], "i64", ["length", b]),
        function("identity", [groups], groups, ["move", a]),
        function("strings", [strings], strings, update(["sort", x])),
        function("make", ["string", nums], row, make),
        function(
            "wide",
            [wide, "string"],
            wide_row,
            ["record", {"data": a, "label": ["move", b]}],
        ),
        function(
            "wide_replace",
            [wide_row, "string"],
            wide_row,
            update(["put_field", x, "label", ["move", b]]),
        ),
        function(
            "split_replace", [split_row, "string"], split_row,
            update(["put_field", x, "tail", ["move", b]]),
        ),
        function("split_drop", [split_row], "i64", ["let", ["drop", a], ["memory_used"]]),
        function(
            "wide_lookup",
            [{"map": ["string", wide]}, {"view": "string"}],
            wide,
            ["get_or", a, b, ["literal", wide, [0] * 63]],
        ),
        function(
            "try_make",
            ["string", nums],
            "i64",
            ["try_alloc", make, ["memory_used"], ["memory_used"]],
        ),
        function("replace", [row, "string"], row, update(["put_field", x, "label", ["move", b]])),
        function("replace_index", [row], row, update(["put_field", x, "index", 17])),
        function("sort", [rows], rows, update(["sort_by", x, "label"])),
        function("sort_index", [rows], rows, update(["sort_by", x, "index"])),
        function("sort_keys", [keys], keys, update(["sort", x])),
        function("sort_map", [groups], groups, update(["sort", x])),
        function(
            "lookup",
            [{"view": groups}, {"view": "string"}],
            "i64",
            ["length", ["field", ["at", entry, 0], "items"]],
        ),
        function(
            "key_view",
            [groups, "string"],
            "bool",
            ["contains", a, ["slice", b, 1, ["sub", ["length", b], 2]]],
        ),
        function(
            "insert",
            [groups, "string", rows],
            groups,
            update(["insert", x, ["move", b], ["move", c]]),
        ),
        function("pop", [groups, "string"], groups, update(["remove", x, b])),
        function("fallback", [counts, "string"], "i64", ["get_or", a, b, 99]),
        function("clear", [groups], "i64", ["let", ["mut", a, ["clear", x]], ["memory_used"]]),
        function("put", [rows, row], rows, update(["put", x, 0, ["move", b]])),
        function("drop", [groups], "i64", ["let", ["drop", a], ["memory_used"]]),
        function(
            "try_push",
            [strings, "string"],
            "i64",
            ["let", ["mut", a, ["try_push", x, ["move", b]]], ["memory_used"]],
        ),
        function(
            "try_insert",
            [groups, "string", rows],
            "i64",
            ["let", ["mut", a, ["try_insert", x, ["move", b], ["move", c]]], ["memory_used"]],
        ),
        function(
            "extend_group",
            [groups, "string", "i64"],
            groups,
            update(
                [
                    "mut",
                    ["get", x, b],
                    ["mut", ["at", x, 0], ["mut", ["field", x, "items"], ["push", x, c]]],
                ]
            ),
        ),
        function(
            "walk",
            [groups],
            "i64",
            [
                "each",
                a,
                0,
                [
                    "add",
                    x,
                    ["add", ["length", ["field", y, "key"]], ["length", ["field", y, "value"]]],
                ],
            ],
        ),
        function("size", [{"view": row}], "i64", ["length", ["field", a, "label"]]),
        function("owner_read", [row], "i64", ["length", ["field", a, "label"]]),
        function("decode", ["bytes"], "string", ["utf8", a]),
        function("read_rows", [rows], "i64", ["call", "$size", first]),
        function(
            "replace_all",
            [strings, "string"],
            strings,
            update(["let", ["clear", x], ["push", y, ["move", b]]]),
        ),
    ]
    tx = call("begin")["tx"]
    plan = call("preview", tx=tx, changes=changes)
    call("stage_review", tx=tx, review=plan["review"])
    call("commit", tx=tx)
    return plan["refs"]


def run(call, ids):
    def execute(name, *args, **opts):
        return call("execute", id=ids[name], args=args, **opts)

    def value(name, *args, **opts):
        return execute(name, *args, **opts)["result"]

    names = ["🦀", "🦀\0", "a", "å", "", "🦊", "έ", "x" * 512, "中", "𐀀", "a\u030a", "\ue000"]
    random.Random(42).shuffle(names)
    items = [
        {"label": name, "items": [i, -i], "index": len(names) - i} for i, name in enumerate(names)
    ]
    data = [{"key": n, "value": [v]} for n, v in zip(names, items)]
    assert value("identity", data) == data
    assert value("make", "λ", [-1]) == {"label": "λ", "index": 42, "items": [-1]}
    # The final lane of a full row is bit 63 in the ownership mask.
    # A borrowed string key also adds two words to the lookup frame.
    payload = list(range(63))
    wide_value = {"data": payload, "label": "λ"}
    assert value("wide", payload, "λ") == wide_value
    assert value("wide_replace", wide_value, "🦊") == dict(wide_value, label="🦊")
    assert value("wide_lookup", [{"key": "λ", "value": payload}], "λ") == payload
    assert value("wide_lookup", [], "") == [0] * 63
    # Owned strings straddle 62 scalar lanes, so the owner mask needs bits 0 and 63.
    split_value = {"head": "keep" * 128, "middle": payload[:62], "tail": "release" * 128}
    changed = value("split_replace", split_value, "replacement")
    assert changed == dict(split_value, tail="replacement")
    assert value("split_drop", changed) == 0
    assert value("try_make", "", [], memory_bytes=96) == 0
    assert value("try_make", "", [], memory_bytes=168) == 168
    assert value("replace", items[0], "new") == dict(items[0], label="new")
    assert value("replace_index", items[0]) == dict(items[0], index=17)
    assert value("sort", items) == sorted(items, key=lambda v: v["label"])
    assert value("sort_index", items) == sorted(items, key=lambda v: v["index"])
    assert value("strings", names) == sorted(names)
    assert value("sort_keys", names) == sorted(names)
    assert value("sort_map", data) == sorted(data, key=lambda v: v["key"])
    assert value("drop", data) == 0
    assert value("clear", data) == 48 + len(data) * 24
    assert value("walk", data) == sum(map(len, names)) + len(data)
    assert value("read_rows", items) == len(names[0])
    assert value("put", items, items[-1]) == [items[-1]] + items[1:]
    assert value("replace_all", names, "z") == ["z"]
    assert value("try_insert", [], "", [], memory_bytes=144) == 48
    assert value("try_insert", [], "", [], memory_bytes=168) == 168
    assert value("try_push", [], "", memory_bytes=96) == 48
    assert value("try_push", [], "", memory_bytes=104) == 104
    assert value("fallback", [{"key": "str", "value": -4}], "str") == -4
    assert value("fallback", [{"key": "str", "value": -4}], "absent") == 99
    assert execute("identity", data + data, error=True)["error"] == "type"
    assert execute("sort_keys", names + names, error=True)["error"] == "type"
    assert execute("lookup", data, "absent", error=True)["error"] == "missing_key"
    for i, name in enumerate(names):
        assert value("lookup", data, name) == 2
        assert value("key_view", data, "x" + name + "z")
        expected = data.copy()
        expected[i] = {"key": name, "value": items}
        assert value("insert", data, name, items) == expected
        expected[i] = data[-1]
        assert value("pop", data, name) == expected[:-1]
        expected[i] = {"key": name, "value": [dict(items[i], items=items[i]["items"] + [17])]}
        assert value("extend_group", data, name, 17) == expected
    assert value("insert", data, "new", items) == data + [{"key": "new", "value": items}]


def outline(call, ids):
    writes = call("expressions", id=ids["replace"], operation="put_field")["items"]
    assert len(writes) == 1 and writes[0]["field"] == "label"
    for name, owner, value, expected in (
        ("owner_read", row, {"label": "abc", "index": 10, "items": [1]}, 3),
        ("decode", "bytes", {"hex": "c3bc"}, "ü"),
    ):
        source = ids[name]
        tx = call("begin")["tx"]
        revision = call("expressions", id=source, depth=0)["revision"]
        edit = call("extract", tx=tx, id=source, name="read", path="", if_revision=revision)
        assert edit["arguments"] == [["borrow", a]]
        assert edit["interface"]["params"] == [{"view": owner}]
        assert call("execute", tx=tx, id=source, args=[value])["result"] == expected
        call("abort", tx=tx)


def invalid(call):
    tx = call("begin")["tx"]
    for reason, params, result, body in [
        ("borrow", [rows], "i64", ["let", ["at", a, 0], ["drop", a]]),
        (
            "borrow",
            [rows],
            "i64",
            ["let", ["field", ["at", a, 0], "items"], ["mut", a, ["clear", x]]],
        ),
        ("borrow", [rows], "i64", ["mut", a, ["mut", ["at", x, 0], ["length", y]]]),
        ("borrow", [groups, "string"], "i64", ["mut", a, ["let", ["get", x, b], ["clear", y]]]),
        ("type", [groups], "i64", ["mut", a, ["mut", ["at", x, 0], 0]]),
        ("type", [keys], "i64", ["mut", a, ["mut", ["at", x, 0], ["clear", x]]]),
        (
            "type",
            [groups],
            "i64",
            ["mut", a, ["mut", ["field", ["at", x, 0], "key"], ["clear", x]]],
        ),
        ("type", [{"view": row}], "i64", ["mut", ["field", a, "items"], ["push", x, 0]]),
        ("type", [row], "i64", ["length", a]),
        ("type", [strings, strings], "i64", ["mut", a, ["extend", x, b]]),
        ("ownership", [strings, "string"], "i64", ["mut", a, ["push", x, b]]),
        (
            "moved",
            [strings, "string"],
            "i64",
            ["mut", a, ["add", ["push", x, ["move", b]], ["length", b]]],
        ),
        ("type", [groups, "string", rows], rows, ["get_or", a, b, ["move", c]]),
    ]:
        payload = function("bad", params, result, body)["args"]["payload"]
        failure = call("create", tx=tx, kind="function", payload=payload, error=True)
        assert failure["error"] == reason, (body, failure)
    assert not call("diff", tx=tx)["total"]
    call("abort", tx=tx)


def command(binary, db, work):
    exe = Path(work) / "extend"
    subprocess.run(
        [binary, "build", db, "-O2", "--entry", "extend_group", "--exe", exe],
        check=True,
        capture_output=True,
        timeout=60,
    )
    data = [{"key": "α\0", "value": [{"label": "🦊", "items": [42, 3], "index": 17}]}]
    child = subprocess.run(
        [exe, json.dumps(data), json.dumps("α\0"), "-7"],
        check=True,
        capture_output=True,
        timeout=10,
    )
    data[0]["value"][0]["items"].append(-7)
    assert json.loads(child.stdout) == data
    for bad in [data + data, [{"key": "x", "value": [{"label": "bad", "index": 12}]}]]:
        child = subprocess.run(
            [exe, json.dumps(bad), '"x"', "42"], capture_output=True, timeout=10, check=False
        )
        assert (
            child.returncode == 1
            and not child.stdout
            and json.loads(child.stderr)["error"] == "argument"
        ), child


def library(opt, db, work, ids):
    package = Path(work) / "native"
    subprocess.run(
        [opt.bin / "graphc", "build", db, "-O2", "--library", package],
        check=True,
        capture_output=True,
        timeout=60,
    )
    header, *members = map(json.loads, (package / "manifest.jsonl").read_text().splitlines())
    lookup = {member["id"]: member for member in members}
    make = lookup[ids["make"]]
    related = lookup[ids["related"]]
    _, text, numbers = make["c_params"]
    record = make["c_result"]
    label = related["c_params"][2]
    (package / "client.c").write_text(f"""
#include "graphc.h"
#include <assert.h>

int main(int argc,char **argv) {{
  (void)argv;
  uint8_t bytes[4096], packed[4096];
  GCMemory m;
  assert(!graphc_init(&m,bytes,sizeof bytes,NULL,0,NULL,0,NULL));
  {text} label;
  {numbers} numbers;
  uint32_t points[] = {{65, 0, 0x10ffff}};
  int64_t data[] = {{-8, 2}};
  assert(!{text}_init(&m, points, 3, &label));
  assert(!{numbers}_init(&m, data, 2, &numbers));
  {record} row = {make["c_function"]}(&m,label,numbers);
  uint64_t size;
  assert(!{record}_export(row,packed,sizeof packed,&size));
  assert(!graphc_release(&m,row.ticket));
  assert(!graphc_used(&m));
  assert(!{record}_import(&m,packed,size,&row));
  assert({record}_get_index(row) == 42);
  {label} loan = {record}_get_label(row);
  assert({label}_length(loan) == 3 && {label}_at(loan, 2) == 0x10ffff);
  if (argc > 1) (void){related["c_function"]}(&m,row,loan);
  assert(!graphc_release(&m,row.ticket) && !graphc_used(&m));
}}
""")
    subprocess.run(
        [
            opt.cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-pedantic",
            "-Werror",
            "client.c",
            header["guards"],
            header["memory_runtime"],
            header["archive"],
            "-o",
            "client",
        ],
        check=True,
        cwd=package,
        timeout=60,
    )
    subprocess.run(["./client"], check=True, cwd=package, timeout=10)
    child = subprocess.run(
        ["./client", "alias"], cwd=package, capture_output=True, timeout=10, check=False
    )
    assert child.returncode == 2 and json.loads(child.stderr)["error"] == "invalid_owner", child


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", default="/usr/bin/cc")
    opt = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "nested.sqlite"
        with Client(
            opt.bin / "graph-mcp", db, "--structured-only", "--timeout-ms", "30000"
        ) as agent:
            ids = build(agent.call)
            run(agent.call, ids)
            outline(agent.call, ids)
            invalid(agent.call)
        command(opt.bin / "graphc", db, work)
        library(opt, db, work, ids)


if __name__ == "__main__":
    main()
