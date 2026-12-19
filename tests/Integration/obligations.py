"""Exercise the application checker via CLI, MCP and standalone native children."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

from native_bindings import Client, kv, program, run, save
from resource_lifetimes import HANDLE, application


def operation(effect="read", **kw):
    return {"format": "graphc.operation/1", "effect": effect, **kw}


def start(role, **kw):
    return operation(
        "lifecycle",
        start=dict(kind="item", state="ready", role=role, capacity=2, overflow="reject", **kw),
    )


def use(**kw):
    return operation("lifecycle", use={"kind": "item", "from": "ready", **kw})


def call(key, *args):
    return ["external", "test." + key, *args]


def main(root, tools, cc):
    app = root / "app"
    cli = tools / "graphc"
    run(root, cli, "init", app, "--template", "command")

    def load(file):
        return json.loads((app / file).read_bytes())

    descriptor, source, sample = map(load, ["graphc.app.json", "graph.json", "tests.json"])

    def check(
        body,
        expected,
        operations=None,
        rows=(),
        args=(),
        error=None,
        returns="i64",
        types=None,
        **extra,
    ):
        caps = {}
        rules = {}
        for name, (params, result, rule) in (operations or {}).items():
            caps["test." + name] = {"params": params, "result": result}
            rules["test." + name] = rule
        policy = {"format": "graphc.obligations/1", "operations": rules, **extra}
        descriptor.update(format="graphc.app/2", obligations=policy)
        payload = {
            "body": body,
            "interface": {"params": types or ["i64"] * len(args), "result": returns},
            "effects": "infer",
        }
        if caps:
            payload["capabilities"] = caps
        source["changes"][0]["args"]["payload"] = payload
        test = {"args": list(args), "subject": "$main", "expected": expected}
        if caps:
            test["replay"] = kv.recording(caps, [("test." + k, a, v) for k, a, v in rows])
        sample["changes"][0]["args"] = test
        for file, value in zip(
            ("graphc.app.json", "graph.json", "tests.json"),
            (descriptor, source, sample),
            strict=True,
        ):
            save(app / file, value)
        return run(app, cli, "test", error=error)

    a, b = ["arg", 0], ["arg", 1]

    def inspect_failure():
        with Client(tools / "graph-mcp", None, "--project", app, "--structured-only") as agent:
            return agent.call("app_obligations", error=True)

    def compare_uncached(failed):
        uncached = subprocess.run(
            [cli, "obligations", "--no-cache"], cwd=app, capture_output=True, timeout=30
        )
        assert uncached.returncode == 2, uncached
        fresh = json.loads(uncached.stdout)
        assert fresh["stats"]["query_reused"] == 0
        assert fresh["outstanding"] == failed["outstanding"]
        assert fresh["diagnostic"] == failed["diagnostic"]
        assert fresh["results"] == failed["results"]

    # Diagnostics must not depend on which arm was evaluated last. A
    # failing unit fixture retains its failure alongside the dropped Result.
    dropped = ["let", ["ok", "i64", 7], 1]
    for arm, yes, no in [("then", dropped, 1), ("else", 1, dropped)]:
        check(["if", ["eq", a, 1], yes, no], 1, args=(1,), error="obligation_join")
        issue = inspect_failure()
        assert issue["diagnostic"]["error"] == "obligation_join"
        assert len(issue["outstanding"]) == 1
        outcome = issue["outstanding"][0]
        assert outcome["branch"] == arm and outcome["kind"] == "result"
        assert outcome["discharge"] == ["branch", "propagate"]
        sample["changes"][0]["args"]["expected"] = 2
        save(app / "tests.json", sample)
        failed = inspect_failure()
        assert not failed["ok"] and not failed["written"]
        assert failed["diagnostic"] == issue["diagnostic"]
        assert failed["outstanding"] == issue["outstanding"]
        assert any(row["status"] == "failed" for row in failed["results"])
        compare_uncached(failed)
    local = ["local", 0]
    check(["let", ["ok", "i64", 7], ["assert", ["is_ok", local], ["unwrap", local]]], 7)
    # A cleanup failure must also account for an earlier error from the body.
    combined = ["match", ["outcome"], "prior", {
        "ok": ["error", "i64", -9],
        "error": ["error", "i64", ["sub", ["ref", "prior"], 100]],
    }]
    for cleanup, expected in [(False, -102), (True, -2)]:
        check(["block", ["using", "f", 1, a, combined], ["return", ["error", "i64", -2]]],
              {"error": expected}, args=(cleanup,), types=["bool"],
              returns={"ok": "i64", "error": "i64"})
    units = [{"unit": "Bytes"}, {"unit": "Millis"}]
    check(["add", a, b], 5, args=(2, 3), params=units, error="semantic_unit")
    check(["add", a, b], 5, args=(2, 3), params=[units[0]] * 2, result=units[0])
    secret = {"labels": ["Secret"]}
    check(["if", ["eq", a, 1], 11, 12], 11, args=(1,), params=[secret], error="information_flow")
    check(["add", a, 1], 3, args=(2,), params=[secret], result=secret)
    check(["block", ["do", ["ok", "i64", 7]], ["return", 1]], 1, error="unchecked_result")
    check(["block", ["ignore_result", ["error", "i64", 7], "Optional metrics"], ["return", 1]], 1)
    check(["block", ["try", "n", ["ok", "i64", 7], 0], ["return", ["ref", "n"]]], 7)
    check(["ok", "i64", 7], {"ok": 7}, returns={"ok": "i64", "error": "i64"})
    local = ["local", 0]
    add_one = ["ok", "i64", ["add", ["unwrap", local], 1]]
    step = ["if", ["is_ok", local], add_one, local]
    for seed, count, expected in [
        (["ok", "i64", 0], 3, 3),
        (["error", "i64", 5], 3, -1),
        (["error", "i64", 5], 0, -1),
    ]:
        loop = ["fold", 3, count, seed, step]
        guarded = ["if", ["and", ["is_ok", local], True], ["unwrap", local], -1]
        check(["let", loop, guarded], expected)
        check(
            ["let", loop, ["if", ["not", ["is_ok", local]], -1, ["unwrap", local]]],
            expected,
        )
    check(["let", loop, 1], 1, error="unchecked_result")
    check(
        ["let", loop, ["let", ["and", ["is_ok", local], True], 1]],
        1,
        error="unchecked_result",
    )
    check(
        ["let", ["fold", 1, 1, seed, ["ok", "i64", 1]], guarded],
        1,
        error="obligation_join",
    )
    # Each delivers an element as a local. Enforce the same Result
    # obligation as indexed reads, independently of the accumulator.
    result = {"ok": "i64", "error": "i64"}
    vector = [{"vector": result}]
    item = ["local", 1]
    good = ([{"ok": 2}, {"ok": 5}],)
    mixed = ([{"ok": 2}, {"error": 4}],)
    for expr in [["each", a, 0, ["unwrap", item]], ["unwrap", ["at", a, 1]]]:
        check(expr, 5, args=good, types=vector, error="unchecked_result")
    check(["each", a, 0, local], 0, args=([],), types=vector, error="unchecked_result")
    issue = inspect_failure()
    assert issue["outstanding"][0]["acquired_by"] == "each"
    assert issue["diagnostic"]["error"] == "unchecked_result"
    assert issue["stats"]["query_reused"] > 0
    compare_uncached(issue)
    total = ["if", ["is_ok", item], ["add", local, ["unwrap", item]], local]
    for values, expected in [(good, 7), (mixed, 2), (([],), 0)]:
        check(["each", a, 0, total], expected, args=values, types=vector)
    prior = ["ok", "i64", 1]
    check(
        ["each", a, prior, item],
        {"error": 4},
        args=mixed,
        types=vector,
        returns=result,
        error="obligation_join",
    )
    add_both = ["ok", "i64", ["add", ["unwrap", local], ["unwrap", item]]]
    step = [
        "if",
        ["is_ok", local],
        ["if", ["is_ok", item], add_both, item],
        ["if", ["is_ok", item], local, item],
    ]
    for values, expected in [(mixed, {"error": 4}), (good, {"ok": 8}), (([],), {"ok": 1})]:
        check(["each", a, prior, step], expected, args=values, types=vector, returns=result)
    attempt = ["mut", local, ["try_push", local, 65]]
    check(["let", ["alloc", "bytes", 1], ["let", attempt, 1]], 1, error="unchecked_result")
    check(["let", ["alloc", "bytes", 1], ["if", attempt, 1, 0]], 1)
    h = ["ref", "h"]
    acquire = ["bind", "h", call("start")]
    finish = ["do", call("finish", h)]
    begin = ("start", [], 9)
    end = ("finish", [9], True)
    ops = {"start": ([], "i64", start("task")), "finish": (["i64"], "bool", use(finish="join"))}
    check(
        ["block", acquire, ["return", 0]],
        0,
        {"start": ops["start"]},
        [begin],
        error="outstanding_obligation",
    )
    with Client(tools / "graph-mcp", None, "--project", app, "--structured-only") as agent:
        failure = agent.call("app_obligations", error=True)
        assert failure["outstanding"][0]["kind"] == "item" and not failure["written"], failure
        assert failure["outstanding"][0]["required"] == ["join", "cancel_join"]
        save(app / "tests.json", {"changes": []})
        draft = agent.call("app_obligations", error=True)
        assert draft["diagnostic"]["error"] == "outstanding_obligation", draft
    body = ["block", acquire, finish, ["return", 1]]
    check(body, 1, ops, [begin, end])
    check(
        body,
        1,
        {**ops, "finish": (["i64"], "bool", use(finish="detach"))},
        [begin, end],
        error="obligation_finish",
    )
    check(
        ["block", acquire, ["do", call("start")], ["return", 0]],
        0,
        {"start": ([], "i64", start("task", exclusive="writer"))},
        [begin, begin],
        error="exclusive_access",
    )
    queue = start("queue")
    queue["start"]["capacity"] = 1
    check(
        ["block", acquire, ["do", call("start")], ["return", 0]],
        0,
        {"start": ([], "i64", queue)},
        [begin, begin],
        error="backpressure",
    )
    branch = ["if", call("step", h), call("finish", h), call("abort", h)]
    rules = {
        **ops,
        "step": (["i64"], "bool", use(to="done", failure="failed")),
        "finish": (["i64"], "bool", use(**{"from": "done", "finish": "join"})),
        "abort": (["i64"], "bool", use(**{"from": "failed", "finish": "cancel_join"})),
    }
    check(
        ["block", acquire, ["do", call("step", h)], ["return", 1]],
        1,
        {"start": ops["start"], "step": rules["step"]},
        [begin, ("step", [9], False)],
        error="outstanding_obligation",
    )
    ticket, decision = inspect_failure()["outstanding"]
    assert ticket["waiting_for"] == decision["ticket"] and not ticket["discharge"]
    assert decision["discharge"] == ["branch"]
    assert decision["transition"] == {
        "ticket": ticket["ticket"],
        "success": "done",
        "failure": "failed",
    }
    for success in [True, False]:
        check(
            ["block", acquire, ["return", branch]],
            True,
            rules,
            [begin, ("step", [9], success), end if success else ("abort", [9], True)],
            returns="bool",
        )
        inverted = ["if", ["not", branch[1]], branch[3], branch[2]]
        check(
            ["block", acquire, ["return", inverted]],
            True,
            rules,
            [begin, ("step", [9], success), end if success else ("abort", [9], True)],
            returns="bool",
        )
    rules["abort"] = (["i64"], "bool", use(finish="cancel_join"))
    check(
        ["block", acquire, ["return", branch]],
        True,
        rules,
        [begin, ("step", [9], True), end],
        returns="bool",
        error="protocol_state",
    )
    effects = {
        "start": ([], "i64", start("transaction")),
        "finish": (["i64"], "bool", use(finish="commit")),
        "send": ([], "i64", operation("irreversible")),
    }
    send = ["do", call("send")]
    sent = ("send", [], 2)
    check(
        ["block", acquire, send, finish, ["return", 1]],
        1,
        effects,
        [begin, sent, end],
        error="transaction_effect",
    )
    check(["block", acquire, finish, send, ["return", 1]], 1, effects, [begin, end, sent])
    send_twice = ["block", send, send, ["return", 1]]
    check(send_twice, 1, {"send": effects["send"]}, [sent, sent], error="retry_limit")
    keyed = {
        "pay": (
            ["i64"],
            "i64",
            operation("irreversible", retry="keyed", key=0, max_attempts=2, timeout_ms=20),
        )
    }
    for key, error, deadline in [(b, "retry_key", 45), (a, "deadline", 35), (a, None, 40)]:
        check(
            ["add", call("pay", a), call("pay", key)],
            2,
            keyed,
            [("pay", [1], 1)] * 2,
            (1, 1),
            error,
            deadline_ms=deadline,
        )
    check(
        call("log", a),
        1,
        {"log": (["i64"], "i64", operation())},
        [("log", [1], 1)],
        (1,),
        "information_flow",
        params=[secret],
    )
    check(
        call("redact", a),
        0,
        {"redact": (["i64"], "i64", operation(params=[secret], clears=["Secret"]))},
        [("redact", [1], 0)],
        (1,),
        params=[secret],
    )
    status = {"try": ([], "bool", operation(must_check=True))}
    check(
        ["block", ["do", call("try")], ["return", 0]],
        0,
        status,
        [("try", [], False)],
        error="unchecked_result",
    )
    check(["if", call("try"), 1, 0], 0, status, [("try", [], False)])
    parent = start("resource")
    parent["start"]["kind"] = "file"
    parents = {
        "open": ([], "i64", parent),
        "start": (["i64"], "i64", start("task", parent="file")),
        "close": (["i64"], "bool", use(kind="file", finish="close")),
        "finish": ops["finish"],
    }
    file = ["ref", "file"]
    setup = [["bind", "file", call("open")], ["bind", "h", call("start", file)]]
    opened = [("open", [], 8), ("start", [8], 9)]
    close = ["do", call("close", file)]
    closed = ("close", [8], True)
    check(
        ["block", *setup, close, finish, ["return", 1]],
        1,
        parents,
        [*opened, closed, end],
        error="exclusive_access",
    )
    blocked, child = inspect_failure()["outstanding"]
    assert blocked["waiting_for"] == child["ticket"] and not blocked["discharge"]
    assert child["discharge"] == ["test.finish"]
    check(["block", *setup, finish, close, ["return", 1]], 1, parents, [*opened, end, closed])
    check(
        ["fold", 3, 2, 0, call("send")],
        2,
        {"send": effects["send"]},
        [sent, sent],
        error="retry_limit",
    )
    stream = {"generation": 1, "nonce": 7}
    writes = {
        "start": ([], HANDLE, start("resource")),
        "finish": ([HANDLE], "bool", use(finish="close")),
        "write": (
            [HANDLE],
            "i64",
            {
                "format": "graphc.operation/2",
                "effect": "protocol_write",
                "max_calls": 2,
                "use": {"kind": "item", "from": "ready"},
            },
        ),
    }
    for count, error in [(2, None), (3, "obligation_limit")]:
        check(
            [
                "block",
                acquire,
                ["bind", "n", ["fold", count, count, 0, call("write", h)]],
                finish,
                ["return", ["ref", "n"]],
            ],
            1,
            writes,
            [("start", [], stream), *[("write", [stream], 1)] * count, ("finish", [stream], True)],
            error=error,
        )
    live(app, root, cli, cc, check)
    pinned = root / "pinned"
    pinned.mkdir()
    application(
        pinned,
        tools,
        cc,
        {
            "open": start("resource"),
            "read": use(to="read"),
            "close": use(**{"from": "read", "finish": "close"}),
        },
    )


def live(app, root, cli, cc, check):
    ticket = {"generation": 1, "nonce": 7}
    ref = ["ref", "task"]
    body = [
        "block",
        ["using", "task", call("spawn"), call("join", ref)],
        ["return", call("work", ref, ["arg", 0])],
    ]
    ops = {
        "spawn": ([], HANDLE, start("task")),
        "join": ([HANDLE], "bool", use(finish="join")),
        "work": ([HANDLE, "i64"], "i64", use()),
    }
    declarations = {}
    for key, (params, result, policy) in ops.items():
        policy["timeout_ms"] = 150
        declarations["test." + key] = {
            "interface": {"params": params, "result": result},
            "obligations": policy,
            "effects": ["process.spawn"],
            "ownership": {
                "resource": "task",
                "mode": {"spawn": "create", "join": "release", "work": "borrow"}[key],
            },
        }
    tape = [("spawn", [], ticket), ("work", [ticket, 2], 42), ("join", [ticket], True)]
    result = check(body, 42, ops, tape, (2,), deadline_ms=600)
    assert result["semantic_obligations"]["reserved_ms"] == 450
    adapter = kv.adapter(cc, Path(__file__).with_name("task_probe.c"), root / "task.o")
    target = kv.graph(cli, "version")["target"]
    contract = {
        "abi": "graphc.native/1",
        "library": "probe",
        "version": "1",
        "targets": [target],
        "assumptions": ["Trust the thread fixture to join before destruction."],
        "operations": declarations,
    }
    binding = dict(
        adapter,
        contract=contract,
        libraries=[],
        library_dirs=[],
        grants=dict.fromkeys(declarations, 1),
    )
    doc = {
        "format": "graphc.native-links/2",
        "target": target,
        "bindings": {"probe": binding},
        "max_resources": 2,
        "transport": None,
    }
    path = save(root / "links.json", doc)
    cmd = [cli, "build", "--native", path]
    built = run(app, *cmd)
    assert built["native"]["format"] == "graphc.obligation-resolution/1"
    # A separate approval can supplement a pinned package. It cannot
    # manufacture an ABI rule for an unbound external site.
    approval = dict(
        doc,
        format="graphc.obligation-links/1",
        protocols={},
        entry=built["entry"],
        policy=built["semantic_obligations"]["policy"],
        obligations=built["native"]["obligations"],
    )
    saved = declarations["test.work"].pop("obligations")
    save(path, approval)
    run(app, *cmd, error="obligation_policy")
    declarations["test.work"]["obligations"] = saved
    save(path, doc)
    exe = Path(built["binary"])
    flags = [item for name in declarations for item in ("--grant", name)]
    assert program(exe, *flags, "2") == 42
    assert program(exe, *flags, "--record", root / "public.json", "2") == 42
    timeout = subprocess.run([exe, *flags, "0"], check=False, capture_output=True, timeout=4)
    assert timeout.returncode == 124, timeout
    for extra in [[], ["--no-cache"]]:
        warm = run(app, *cmd, *extra)
        assert warm["native"] == built["native"]
    ops["work"][2]["timeout_ms"] = 120
    check(body, 42, ops, tape, (2,), deadline_ms=600)
    run(app, *cmd, error="obligation_policy")
    save(path, doc)
    changed = run(app, *cmd)
    assert changed["native"]["digest"] != built["native"]["digest"]
    assert changed["artifact"] == built["artifact"]
    secret = {"labels": ["Secret"]}
    ops["work"][2].update(params=[{}, secret], clears=["Secret"])
    check(body, 42, ops, tape, (2,), deadline_ms=600, params=[secret])
    save(path, doc)
    classified = Path(run(app, *cmd)["binary"])
    program(classified, *flags, "--record", root / "secret.json", "2", error="capability_denied")
    program(classified, *flags, "--probe-stream", "2", error="capability_denied")
    assert not (root / "secret.json").exists()


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--bin", type=Path, required=True)
    p.add_argument("--cc", required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(Path(work), a.bin.resolve(), a.cc)
