"""Checked wrapper provenance, conditional dispatch and standalone native links."""
import argparse
from pathlib import Path
import tempfile

from flow import a, create
from native_bindings import Client, kv, program, run, save
from specializations import stage

outcome = {"ok": "i64", "error": "i64"}
unary = {"params": ["i64"], "result": "i64"}
caps = {"probe.tick": unary}
local = ["local", 0]


def check(root, tools, cc):
    mcp, cli, db = tools / "graph-mcp", tools / "graphc", root / "wrappers.sqlite"
    body = ["let", ["external", "probe.tick", a], ["if", ["lt", local, 0],
            ["error", "i64", local], ["ok", "i64", local]]]
    flags = {"effects": [], "capabilities": caps}
    with Client(mcp, db, "--allow-spec-changes") as agent:
        ids = stage(agent.call, [
            create("wrap", ["i64"], outcome, body, inline=True, **flags),
            create("consumer", ["i64"], outcome, ["call", "$wrap", a], **flags),
            create("bypass", ["i64"], outcome, body, **flags),
            create("wrong", ["i64"], outcome, body, inline=True, **flags),
        ])
        for label, fn in [
            ("type", create("scalar", ["i64"], "i64", a, inline=True)),
            ("type", create("marker", ["i64"], outcome, body, inline=False, **flags)),
            ("type", create("failure", ["i64"], "i64", a, failure="false")),
        ]:
            diagnostic = agent.call("preview", changes=[fn], error=True)
            assert diagnostic["error"] == label, diagnostic
        reply = ["external", "probe.tick", a]
        unchecked = [
            ["let", reply, ["ok", "i64", 0]],
            ["ok", "i64", reply],
            ["let", reply, ["if", ["lt", a, 0], body[2], ["ok", "i64", 0]]],
            ["let", reply, ["let", local, ["ok", "i64", local]]],
            ["let", reply, ["ok", "i64", ["if", ["lt", local, 0], 0, local]]],
            ["let", reply, ["fold", 1, 0, ["ok", "i64", 0],
                            ["if", ["lt", ["local", 2], 0], ["error", "i64", 1], local]]],
        ]
        for expr in unchecked:
            wrapper = create("unsafe", ["i64"], outcome, expr, inline=True, **flags)
            rejection = agent.call("preview", changes=[wrapper], error=True)
            assert rejection["error"] == "unchecked_result", rejection
            assert rejection["location"]["operation"] == "external", rejection
        tagged = {"record": {"status": "i64", "value": "i64"}}
        bad = create("untested", ["i64"], tagged, ["record", {"status": 0, "value": reply}],
                     inline=True, failure="status", **flags)
        rejection = agent.call("preview", changes=[bad], error=True)
        assert rejection["error"] == "unchecked_result", rejection
        checked = create("forward", ["i64"], tagged, ["record", {"status": reply, "value": a}],
                         inline=True, failure="status", **flags)
        agent.call("preview", changes=[checked])

    version = kv.graph(cli, "version")
    target = version["target"]
    for optimization in [[], ["-O2"]]:
        with Client(mcp, db, *optimization, "--solver-ms", "12000") as agent:
            for triple in version["targets"]:
                report = agent.call("validate_translation", id=ids["consumer"], triple=triple,
                                    request={"stage": "backend"})
                assert report["status"] == "proven", (triple, report)
                assert report["machine_code_checked"] and report["external_sites"], report
                assert not report["provider_checked"] and not report["stats"]["jit_links"]

    obj = kv.adapter(cc, Path(__file__).with_name("native_probe.c"), root / "probe.o")
    calls = ["abort", "fclose", "fopen", "fputc", "free", "malloc", "memcpy", "strcmp"]
    wrapper = {"format": "graphc.wrapper/1", "inline": True, "function": "wrap",
               "outcome": "result", "calls": calls}
    operation = {"interface": unary, "ownership": "value", "effects": ["device.read"]}
    contract = {
        "abi": "graphc.native/1", "library": "probe", "version": "1",
        "targets": [target], "assumptions": ["Trust the fixed test adapter."],
        "operations": {"probe.tick": operation},
    }
    binding = {**obj, "grants": {"probe.tick": 1}, "contract": contract, "libraries": []}
    document = {"format": "graphc.native-links/1", "target": target,
                "max_resources": 0, "bindings": {"probe": binding}}

    def build(name="consumer", error=None):
        exe = root / ("blocked" if error else "checked")
        run(root, cli, "build", db, "--root", ids[name], "--native",
            save(root / "links.json", document), "--exe", exe, error=error)
        if error:
            assert not exe.exists()
        return exe

    build(error="native_contract")
    operation["wrapper"] = wrapper
    exe = build()
    for x in [-7, 0, 7]:
        result = program(exe, "--grant", "probe.tick", str(x))
        assert result == ({"error": x} if x < 0 else {"ok": x})
    build("bypass", "native_wrapper")
    build("wrong", "native_wrapper")
    for changed in [
        {"format": "graphc.wrapper/2"}, {"inline": False}, {"calls": ["b", "a"]},
        {"calls": ["a", "a"]}, {"calls": ["?"]}, {"outcome": "infallible", "reason": " "},
        {"outcome": "release"}, {"outcome": "optional"}, {"reason": "ignored"},
    ]:
        operation["wrapper"] = {**wrapper, **changed}
        build(error="native_contract")
    operation["wrapper"] = {**wrapper, "outcome": "status"}
    build(error="native_wrapper")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        check(Path(work), args.bin.resolve(), args.cc)
