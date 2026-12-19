"""Buffered calls across the isolated worker, deterministic evidence and native bridge."""

import argparse
import copy
import json
import sys
import tempfile
from pathlib import Path

if sys.argv[1] == "--provider":
    request = json.load(sys.stdin)
    with open(sys.argv[2], "a") as log:
        print(request["name"], file=log)
    args = request["args"]
    if sys.argv[3] == "bad":
        output = {"hex": "xx"}
    elif sys.argv[3] == "oversize":
        output = {"hex": "ff" * 65537}
    elif request["name"] == "demo.count":
        output = len(args[0]["hex"]) // 2 + len(args[1].encode("utf-8")) + args[2]
    elif request["name"] == "demo.zero":
        output = ""
    else:
        output = args[-1]
    print(json.dumps({"result": output}))
    sys.exit(0)

from native_bindings import Client, kv, program, run, save

vector = {"vector": "i64"}
view = {"view": "bytes"}
text = {"view": "string"}
a, b, c = (["arg", i] for i in range(3))


def endpoint(params, result, inputs, maximum):
    return {
        "params": params,
        "result": result,
        "buffers": {"lifetime": "call", "inputs": inputs, "result": maximum},
    }


def create(name, interface, body=None, params=None):
    if params is None:
        params = [
            t["view"] if isinstance(t, dict) and "view" in t else t for t in interface["params"]
        ]
    if body is None:
        body = [
            "external",
            "demo." + name,
            *[
                ["borrow", ["arg", i]] if isinstance(t, dict) and "view" in t else ["arg", i]
                for i, t in enumerate(interface["params"])
            ],
        ]
    return {
        "op": "graph.create",
        "args": {
            "kind": "function",
            "id": "$" + name,
            "name": name,
            "payload": {
                "interface": {"params": params, "result": interface["result"]},
                "capabilities": {"demo." + name: interface},
                "body": body,
                "effects": "infer",
            },
        },
    }


def grant(work, caps, mode="echo"):
    command = [
        sys.executable,
        "-I",
        str(Path(__file__).resolve()),
        "--provider",
        str(work / "log"),
        mode,
    ]
    return save(
        work / "grant.json",
        {
            "format": "graphc.capabilities/1",
            "grants": {
                name: {"command": command, "max_calls": 3, "timeout_ms": 5000, "interface": iface}
                for name, iface in caps.items()
            },
        },
    )


def tape(name, iface, args, result):
    return {
        "format": "graphc.replay/2",
        "capabilities": {"demo." + name: iface},
        "calls": [{"case": 0, "name": "demo." + name, "args": args, "result": result}],
    }


blob = endpoint([view], "bytes", [65536], 65536)
unicode = endpoint([text], "string", [65536], 65536)
values = endpoint([{"view": vector}], vector, [65536], 65536)
count = endpoint([view, text, "i64"], "i64", [8, 8, 0], 0)
empty = endpoint([], "string", [], 64)


def build(work, cli, db):
    changes = [
        create("blob", blob),
        create("text", unicode),
        create("values", values),
        create("zero", empty),
        create(
            "count", count, ["external", "demo.count", ["slice", a, 1, 2], ["slice", b, 0, 2], c]
        ),
        create("window", blob, ["external", "demo.window", ["slice", ["input_view"], 1, 3]], []),
        create(
            "twice",
            blob,
            [
                "block",
                ["bind", "copy", ["external", "demo.twice", ["borrow", a]]],
                ["return", ["external", "demo.twice", ["borrow", ["ref", "copy"]]]],
            ],
        ),
    ]
    n = {"hex": "00ff80"}
    for name, iface, args, expected in [
        ("blob", blob, [n], n),
        ("text", unicode, ["é\0"], "é\0"),
        ("values", values, [[1, -2]], [1, -2]),
        ("count", count, [{"hex": "ff112200"}, "é👍x", 1], 9),
        ("zero", empty, [], ""),
    ]:
        recorded = args if name != "count" else [{"hex": "1122"}, "é👍", 1]
        changes.append(
            {
                "op": "graph.add_test",
                "args": {
                    "id": kv.identity("probe." + name),
                    "subject": "$" + name,
                    "args": args,
                    "expected": expected,
                    "replay": tape(name, iface, recorded, expected),
                },
            }
        )
    result = kv.graph(cli, "apply", db, "--allow-spec-changes", data={"changes": changes})
    assert result["ok"] and result["stats"]["test_executions"] == 5
    assert result["stats"]["external_replayed"] == 5 and result["stats"]["external_calls"] == 0
    return {
        name: iface
        for row in changes
        if row["op"] == "graph.create"
        for name, iface in row["args"]["payload"]["capabilities"].items()
    }


def worker(work, tools, db, caps):
    grants = grant(work, caps)
    data = {"hex": "00ff" * 8192}
    with Client(
        tools / "graph-mcp",
        db,
        "--structured-only",
        "--capabilities",
        grants,
        "--timeout-ms",
        "15000",
    ) as agent:
        call = agent.call
        found = call("search", kind="function")
        ids = {row["name"]: row["id"] for row in found["items"]}

        def execute(key, args, **options):
            return call("execute", id=ids[key], args=args, **options)

        assert execute("blob", [data], error=True)["error"] == "capability_denied"
        for name, args, expected, extra in [
            ("blob", [data], data, {}),
            ("blob", [{"hex": ""}], {"hex": ""}, {}),
            ("text", ["x🤖\0é" * 1000], "x🤖\0é" * 1000, {}),
            ("values", [[0, -(2**63), 2**63 - 1] * 95], [0, -(2**63), 2**63 - 1] * 95, {}),
            ("zero", [], "", {}),
            ("count", [{"hex": "ff001155"}, "é👍z", 7], 15, {}),
            ("window", [], {"hex": "00ff22"}, {"input": {"hex": "0100ff22"}}),
            ("twice", [data], data, {}),
        ]:
            live = execute(name, args, live=True, **extra)
            assert live["result"] == expected
            record = live["replay"]
            assert record["format"] == "graphc.replay/2"
            replay = execute(name, args, replay=record, **extra)
            assert replay["result"] == expected
            assert replay["stats"]["external_calls"] == 0
            assert (
                replay["stats"]["external_replayed"]
                == live["stats"]["external_calls"]
                == (2 if name == "twice" else 1)
            )
            assert replay["external"]["digest"] == live["external"]["digest"]
        small = {"hex": "61"}
        observed = execute("blob", [small], live=True)["replay"]
        tampered = copy.deepcopy(observed)
        tampered["format"] = "graphc.replay/1"
        assert execute("blob", [small], replay=tampered, error=True)["error"] == "replay"
        tampered = copy.deepcopy(observed)
        tampered["capabilities"]["demo.blob"]["buffers"]["result"] = 32
        assert execute("blob", [small], replay=tampered, error=True)["error"] == "replay"
        assert execute("blob", [data], replay=observed, error=True)["error"] == "replay_mismatch"
        assert (
            execute("blob", [small], memory_bytes=49, replay=observed, error=True)["error"]
            == "allocation"
        )
        before = (work / "log").read_bytes()
        assert (
            execute("blob", [{"hex": "42" * 65537}], live=True, error=True)["error"]
            == "capability_limit"
        )
        assert (work / "log").read_bytes() == before
        invalid(call)
    return ids


def literals(work, tools):
    db = work / "literal.sqlite"
    text = "a🤖\0é" * 800
    with Client(tools / "graph-mcp", db, "--structured-only") as agent:
        call = agent.call
        tx = call("begin")["tx"]

        def create(name, typ, body):
            payload = {"interface": {"params": [], "result": typ}, "effects": "infer", "body": body}
            return call("create", tx=tx, kind="function", name=name, payload=payload)["id"]

        string = create("string", "string", ["text_literal", text])
        blob = create("bytes", "bytes", ["bytes_literal", text])
        empty = create("empty", "bytes", ["bytes_literal", ""])
        maybe = create(
            "try", "i64", ["try_alloc", ["text_literal", "λ"], ["length", ["local", 0]], -1]
        )
        call("commit", tx=tx)
        assert call("execute", id=string, args=[])["result"] == text
        assert call("execute", id=blob, args=[])["result"] == {"hex": text.encode().hex()}
        assert call("execute", id=empty, args=[])["result"] == {"hex": ""}
        assert call("execute", id=maybe, args=[], memory_bytes=52)["result"] == 1
        assert call("execute", id=maybe, args=[], memory_bytes=51)["result"] == -1
        failure = call("execute", id=blob, args=[], memory_bytes=48, error=True)
        assert (
            failure["error"] == "allocation" and failure["location"]["operation"] == "bytes_literal"
        )
    exe = work / "literal"
    run(work, tools / "graphc", "build", db, "--root", string, "--exe", exe)
    assert program(exe) == text


def invalid(call):
    for iface, reason in [
        ({"params": [view], "result": "bytes"}, "capability"),
        (endpoint([view], "bytes", [0], 42), "capability"),
        (endpoint([view], "bytes", [5], 0), "capability"),
        (endpoint([view], "bytes", [65537], 16), "capability"),
        (endpoint([view, text], "i64", [40000, 40000], 0), "capability"),
        (endpoint(["bytes"], "i64", [24], 0), "lifetime"),
        (endpoint([{"mut": "bytes"}], "i64", [24], 0), "lifetime"),
        (endpoint([view], view, [5], 5), "lifetime"),
        (endpoint([], vector, [], 7), "capability"),
        (endpoint([], {"map": ["i64", "i64"]}, [], 64), "capability"),
        (endpoint(["i64"], "i64", [0], 0), "capability"),
        (dict(blob, buffers=dict(blob["buffers"], lifetime="forever")), "capability"),
    ]:
        error = call("preview", changes=[create("invalid", iface)], error=True)
        assert error["error"] == reason, error
    # The first operand's read loan must still be live when a later argument
    # tries to drop the owner. It must end as soon as the call returns.
    use = endpoint([view, "i64"], "i64", [32, 0], 0)
    conflict = create("drop", use, ["external", "demo.drop", ["borrow", a], ["drop", a]], ["bytes"])
    assert call("preview", changes=[conflict], error=True)["error"] == "borrow"
    clean = create(
        "drop",
        use,
        ["block", ["do", ["external", "demo.drop", ["borrow", a], 0]], ["return", ["drop", a]]],
        ["bytes"],
    )
    call("preview", changes=[clean])
    explicit = create("invalid", blob)
    explicit["args"]["payload"]["effects"] = []
    assert call("preview", changes=[explicit], error=True)["error"] == "effects"


def native(work, tools, cc, db, caps, ids):
    cli = tools / "graphc"
    adapter = kv.adapter(cc, Path(__file__).with_name("native_buffers.c"), work / "buffers.o")
    target = run(work, cli, "version")["target"]
    for key, args, expected in [
        ("blob", [{"hex": "ff00" * 3500}], {"hex": "ff00" * 3500}),
        ("text", ["x🤖\0é" * 1000], "x🤖\0é" * 1000),
        ("values", [[0, -(2**63), 2**63 - 1] * 95], [0, -(2**63), 2**63 - 1] * 95),
        ("zero", [], ""),
        ("count", [{"hex": "ff001155"}, "é👍z", 7], 15),
        ("twice", [{"hex": "ff00"}], {"hex": "ff00"}),
    ]:
        name = "demo." + key
        operations = {name: {"interface": caps[name], "ownership": "value", "effects": []}}
        contract = {
            "abi": "graphc.native/2",
            "library": "buffers",
            "version": "2",
            "targets": [target],
            "assumptions": ["Trust the fixed buffer test adapter."],
            "operations": operations,
        }
        link = {
            "format": "graphc.native-links/1",
            "target": target,
            "max_resources": 0,
            "bindings": {
                "buffers": {**adapter, "grants": {name: 2}, "contract": contract, "libraries": []}
            },
        }
        exe = work / key
        links = work / "links.json"
        command = [cli, "build", db, "--root", ids[key], "--native", links, "--exe", exe]
        if key == "blob":
            contract["abi"] = "graphc.native/1"
            save(links, link)
            run(work, *command, error="native_contract")
            contract["abi"] = "graphc.native/2"
            old = operations[name]["interface"]
            operations[name]["interface"] = dict(old, buffers=dict(old["buffers"], result=1024))
            save(links, link)
            run(work, *command, error="capability_denied")
            operations[name]["interface"] = old
        save(links, link)
        if key != "twice":
            with Client(tools / "graph-mcp", db) as agent:
                plan = agent.call("adapter_plan", id=kv.identity("probe." + key))
            probe = dict(format="graphc.adapter-probes/1", environment="buffers",
                         tests=[plan["test"]], options={}, grants=plan["grants"])
            report = run(work, *command, "--probe", save(work/"probe.json", probe))
            assert report["conformance"]["live_executions"] == 1
        else:
            report = run(work, *command)
        assert report["native"]["bindings"]["buffers"]["contract"] == contract
        params = list(map(json.dumps, args))
        program(exe, *params, error="capability_denied")
        flags = ["--grant", name]
        assert program(exe, *flags, *params) == expected
        record = work / (key + "-native.json")
        assert program(exe, *flags, "--record", record, *params) == expected
        assert not record.stat().st_mode & 0o077
        before = record.read_bytes()
        recording = json.loads(before)
        assert recording["format"] == "graphc.replay/2" and recording["capabilities"] == {
            name: caps[name]
        }
        assert len(recording["calls"]) == (2 if key == "twice" else 1)
        replay = run(work, cli, "run", db, "--root", ids[key], "--replay", record, "--", *params)
        assert replay["result"] == expected and replay["stats"]["external_calls"] == 0
        assert replay["stats"]["external_replayed"] == len(recording["calls"])
        program(exe, *flags, "--record", record, *params, error="file")
        assert record.read_bytes() == before
        if key == "twice":
            huge = json.dumps({"hex": "ff" * 34000})
            program(exe, *flags, "--record", work / "overflow", huge, error="capability_limit")
            assert not (work / "overflow").exists()
        if key == "text":
            for value in ("u", "p", "l", "b"):
                program(exe, *flags, json.dumps(value), error="capability_response")
            program(exe, *flags, "--record", work / "failed", '"x"', error="capability_failed")
            assert not (work / "failed").exists()
        if key == "values":
            program(exe, *flags, "[42]", error="capability_response")
        if key == "count":
            # Byte bounds count the UTF-8 transfer after slicing by scalar.
            assert program(exe, *flags, '{"hex":"010203"}', json.dumps("🤖🤖"), "1") == 11


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--cc", default="/usr/bin/cc")
    opts = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        literals(work, opts.bin)
        db = work / "buffers.sqlite"
        cli = opts.bin / "graphc"
        caps = build(work, cli, db)
        ids = worker(work, opts.bin, db, caps)
        native(work, opts.bin, opts.cc, db, caps, ids)
        data = {"hex": "01ff" * 2500}
        args = ["--", json.dumps(data)]
        command = [cli, "run", db, "--root", ids["blob"]]
        for mode in ("bad", "oversize"):
            run(
                work,
                *command,
                "--capabilities",
                grant(work, caps, mode),
                *args,
                error="capability_response",
            )
        path = work / "recording.json"
        live = run(work, *command, "--capabilities", grant(work, caps), "--record", path, *args)
        assert live["result"] == data and not path.stat().st_mode & 0o077
        before = (work / "log").read_bytes()
        for flags in [[], ["--no-cache", "-O2"]]:
            replay = run(work, *command, "--replay", path, *flags, *args)
            assert replay["result"] == data and replay["stats"]["external_replayed"] == 1
        warm = run(work, cli, "verify", db)
        fresh = run(work, cli, "verify", db, "--no-cache")
        assert warm["ok"] and fresh["ok"] and warm["snapshot"] == fresh["snapshot"]
        assert warm["stats"]["test_executions"] == 0 and fresh["stats"]["test_executions"] == 5
        assert fresh["stats"]["external_replayed"] == 5
        assert (work / "log").read_bytes() == before


if __name__ == "__main__":
    main()
