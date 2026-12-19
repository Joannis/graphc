"""Structured task entries use one typed graph in the worker and the linked scheduler."""

import json
import os
import random
import subprocess
import tempfile
import time
from pathlib import Path

from application import Client, allow, mcp, read, run, same, save
from rally_query import copy_margin


def native(artifact, *args, status=0):
    proc = subprocess.run(
        [artifact["binary"], "--task-stats", *map(str, args)],
        check=False,
        capture_output=True,
        timeout=15,
    )
    assert proc.returncode == status, proc
    stats, *errors = [json.loads(line) for line in proc.stderr.splitlines()]
    receipt = stats["task_group"]
    if status:
        assert len(errors) == 1 and not proc.stdout, proc
        return errors[0], receipt
    assert not errors, proc
    return json.loads(proc.stdout), receipt


def discovery(root):
    with Client(mcp, root / "example.sqlite", allow, "--structured-only") as agent:
        definition = agent.call("describe", topic="tasks")
        tx = agent.call("begin")["tx"]
        refs = agent.call("batch", tx=tx, changes=definition["changes"])["refs"]
        report = agent.call("commit", tx=tx)
        assert report["ok"], report
        main = agent.call("query", id=refs["main"], fields=["tasks"])
        assert main["tasks"]["join"]["call"] == refs["combine"] and "payload" not in main
        assert agent.call("query", id=refs["left"], fields=["tasks"])["tasks"] is None
        value = agent.call("execute", id=refs["main"], args=[])
        assert value["result"] == 42 and value["tasks"]["channels"] == 2
        assert main["entry_only"]
        rows = agent.call("compile", id=refs["main"])["items"]
        assert [unit["tasks"] for unit in rows if "tasks" in unit] == [value["tasks"]]
        for ir in ("mlir", "llvm_ir"):
            assert agent.call("compile", id=refs["main"], emit=ir)["tasks"] == value["tasks"]
        # A proof about a returned value is not a host scheduling or resource bound.
        estimate = agent.call(
            "stdlib.estimate_resources", id=refs["main"], constraints={"allocations": 0}
        )["items"][0]
        assert estimate["resource_evidence"]["unresolved"] == "task_group"
        assert estimate["obligations"][0]["status"] == "unknown"


def starter(root):
    with Client(mcp, None, "--project", root, allow, "--structured-only") as agent:
        tools = {t["name"]: t["inputSchema"] for t in agent.rpc("tools/list", {})["tools"]}
        assert "tasks" in tools["graph.app_init"]["properties"]["template"]["enum"]
        app = agent.call("describe", topic="packages")["application"]
        assert "tasks" in app["templates"]
        assert app["task_group"]["format"] == "graphc.tasks/1"
        created = agent.call("app_init", template="tasks")
        assert created["application"]["format"] == "graphc.app/2"
        proposal = agent.call("app_obligations")
        assert proposal["tasks"]["channel_bytes"] == 16
        assert proposal["stats"]["test_executions"] == 4
        assert proposal["stats"]["solver_checks"] > 0
        assert not proposal["written"]
        first = agent.call("app_build", if_review=proposal["review"])
        assert first["tasks"] == proposal["tasks"]
        assert first["stats"]["solver_checks"] == first["stats"]["test_executions"] == 0
        assert first["stats"].get("tasks_started", 0) == 0
        observed = agent.call("app_run", locked=True)
        assert observed["result"] == 42 and observed["mode"] == "task_group"
        assert observed["stats"]["tasks_started"] == 3
        assert observed["stats"]["parallel_groups"] == 1
        assert observed["stats"]["tasks_cancelled"] == observed["stats"]["tasks_skipped"] == 0
        assert observed["stats"]["external_calls"] == 0
        assert agent.call("app_run", path="elsewhere", error=True)["error"] == "field"
    assert native(first) == (42, {"started": 3, "peak": 2, "cancelled": 0, "skipped": 0})
    assert run(root, "run", "--standalone", "--locked") == 42
    assert run(root, "test", "--locked", "--policy", "critical")["ok"]
    warm = run(root, "build", "--locked")
    fresh = run(root, "build", "--locked", "--no-cache")
    same(warm, fresh)
    assert warm["tasks"] == fresh["tasks"] == first["tasks"]
    assert native(fresh) == native(warm)
    binary = root / "detached"
    standalone = run(root, "build", first["database"], "--root", first["entry"], "--exe", binary)
    assert standalone["tasks"] == first["tasks"]
    assert standalone["artifact"] == first["artifact"]
    assert native({"binary": binary}) == native(first)

    # A scheduling edit keeps logical proofs and native thunks, but must
    # execute the entry test against the new plan and relink the command.
    source = read(root / "graph.json")
    main = source["changes"][-1]["args"]["payload"]
    tasks = main["tasks"]
    preview = run(root, "build", "--preview")
    tasks["workers"] = 1
    save(root / "graph.json", source)
    run(root, "build", "--if-review", preview["review"], error="conflict")
    serial = run(root, "build", "--locked")
    assert serial["tasks"]["schedule"] != first["tasks"]["schedule"]
    assert serial["artifact"] != first["artifact"]
    assert serial["stats"]["solver_checks"] == serial["stats"]["compilation_executions"] == 0
    assert serial["stats"]["test_executions"] == 1, serial
    assert serial["stats"]["parallel_groups"] == 0
    assert native(serial)[1]["peak"] == 1
    assert run(root, "run", "--locked")["result"] == 42
    assert native(run(root, "build", "--locked", "--no-cache")) == native(serial)

    for patch in (
        {"workers": 9},
        {"deadline_ms": 0},
        {"channel_bytes": 0},
        {"spawn": []},
        {"unbounded": True},
        {"spawn": [tasks["spawn"][0]] * 2},
        {"join": {"call": "$combine", "args": [["channel", "left"]] * 2}},
        {"spawn": [{**tasks["spawn"][0], "args": [["channel", "right"]]}, tasks["spawn"][1]]},
    ):
        main["tasks"] = {**tasks, **patch}
        save(root / "graph.json", source)
        run(root, "build", error="task_group")
    main["tasks"] = tasks
    main["body"] = 0
    save(root / "graph.json", source)
    run(root, "build", error="task_group")
    del main["body"]
    tasks["channel_bytes"] = 15
    save(root / "graph.json", source)
    for flags in ([], ["--no-cache"]):
        rejected = run(root, "build", *flags, failed=True)
        assert any(row["error"] == "task_group" for row in rejected["diagnostics"]), rejected
    # The previously committed program remains independently runnable.
    pinned = run(root, "run", serial["database"], "--root", serial["entry"])
    assert pinned["result"] == 42 and pinned["stats"]["parallel_groups"] == 0
    assert pinned["tasks"] == serial["tasks"]
    detached = run(root, "build", serial["database"], "--root", serial["entry"])
    assert detached["artifact"] == serial["artifact"]

    # Source labels disappear on lowering. Deadlines affect the host
    # schedule. Declaration order also affects the checked expression.
    tasks["channel_bytes"] = 16
    previous = serial
    for edit in ("label", "deadline", "order"):
        if edit == "label":
            tasks["spawn"][0]["channel"] = "renamed"
            tasks["join"]["args"][0] = channel("renamed")
        elif edit == "deadline":
            tasks["deadline_ms"] += 1000
        else:
            tasks["spawn"].reverse()
        save(root / "graph.json", source)
        current = run(root, "build", "--locked")
        assert (current["artifact"] == previous["artifact"]) == (edit == "label")
        assert (current["tasks"] == previous["tasks"]) == (edit == "label")
        stats = current["stats"]
        assert stats["solver_checks"] == stats["compilation_executions"] == int(edit == "order")
        assert stats["test_executions"] == 1
        warm = run(root, "build", "--locked")
        assert warm["artifact"] == current["artifact"] and warm["tasks"] == current["tasks"]
        same(warm, run(root, "build", "--locked", "--no-cache"))
        previous = current


def function(name, params, result, **fields):
    payload = {"interface": {"params": params, "result": result}, "effects": [], **fields}
    return {
        "op": "graph.create",
        "args": {"kind": "function", "id": "$" + name, "payload": payload},
    }


def case(name, args, expected):
    return {
        "op": "graph.add_test",
        "args": {"subject": "$" + name, "args": args, "expected": expected},
    }


def channel(name):
    return ["channel", name]


def sender(name, *args, **kw):
    return {"channel": name, "call": "$" + name, "args": list(args), **kw}


def differential(root):
    """Compare mixed dependencies and speculative errors with independent integer arithmetic."""
    rng = random.Random(25337236)
    x, y = ["arg", 0], ["arg", 1]
    outcome = {"ok": "i64", "error": "i64"}
    affine = ["add", ["sub", ["mul", x, 5], ["mul", y, 3]], 7]
    reject = ["eq", ["bit_and", y, 7], 0]
    check = ["if", reject, ["error", "i64", x], ["ok", "i64", ["add", x, y]]]
    params = ["i64", "i64"]
    helpers = [
        function("affine", params, "i64", body=affine),
        function("check", params, outcome, body=check),
        function("diff", params, outcome, body=["ok", "i64", ["sub", x, y]]),
    ]

    def generate(index):
        jobs, unused = [], []
        available = [x, y]

        def append(a, b):
            name = f"v{len(jobs)}"
            target = rng.choice(["affine", "check"])
            job = {"channel": name, "call": "$" + target, "args": [a, b]}
            if target == "check":
                job["cancel_on_error"] = True
            jobs.append(job)
            for arg in (a, b):
                if arg in unused:
                    unused.remove(arg)
            unused.append(channel(name))
            available.append(channel(name))

        for _ in range(3 + index % 6):
            append(rng.choice(available), rng.choice(available))
        # Fold all remaining outputs into the join. Previously consumed
        # channels remain available for independent readers.
        while len(unused) > 2:
            append(*rng.sample(unused, 2))
        if len(unused) == 1:
            unused.append(rng.choice(available))
        return {
            "format": "graphc.tasks/1",
            "workers": 1 << (index % 4),
            "deadline_ms": 5000,
            "spawn": jobs,
            "join": {"call": "$diff", "args": unused},
        }

    def wrap(value):
        return (value + (1 << 63)) % (1 << 64) - (1 << 63)

    def expected(plan, row):
        sent = {}

        def receive(source):
            kind, key = source
            return row[key] if kind == "arg" else sent[key]

        for job in plan["spawn"]:
            a, b = map(receive, job["args"])
            if job["call"] == "$check":
                if b % 8 == 0:
                    return {"error": a}
                value = a + b
            else:
                value = 5 * a - 3 * b + 7
            sent[job["channel"]] = wrap(value)
        a, b = map(receive, plan["join"]["args"])
        return {"ok": wrap(a - b)}

    for flags in ([], ["-O2"]):
        with Client(
            mcp, root / "plans.sqlite", allow, "--structured-only", "--timeout-ms", "60000", *flags
        ) as agent:
            for index in range(16):
                plan = generate(index)
                rows = [[-(1 << 63), (1 << 63) - 1], [0, 0], [1, 0], [0, 1], [3, 4], [-1, -1]]
                rows += [[wrap(rng.getrandbits(64)), wrap(rng.getrandbits(64))] for _ in range(8)]
                edits = helpers + [function("root", params, outcome, tasks=plan)]
                tx = agent.call("begin")["tx"]
                refs = agent.call("batch", tx=tx, changes=edits)["refs"]
                actual = agent.call("execute", tx=tx, id=refs["root"], inputs=rows)
                assert actual["results"] == [expected(plan, row) for row in rows], (plan, rows)
                stats = actual["stats"]
                assert stats["tasks_started"] + stats["tasks_skipped"] == (
                    len(plan["spawn"]) + 1
                ) * len(rows)
                agent.call("abort", tx=tx)


def imports(root):
    workspace = root / "packages"
    workspace.mkdir()
    run(workspace, "package", "init", "local.math")
    catalog = run(workspace, "package", "build")["sources"]
    run(root, "init", "--template", "command", "--checked")
    run(root, "add", "local.math", selector=catalog)
    config = read(root / "graphc.app.json")
    config["imports"] = {"base": ["local.math", "identity"]}
    save(root / "graphc.app.json", config)
    pair = {"record": {"wins": "i64", "points": "i64"}}
    value = {"wins": 3, "points": 10}
    a, b = ["arg", 0], ["arg", 1]
    schedule = {
        "format": "graphc.tasks/1",
        "workers": 2,
        "deadline_ms": 2000,
        "spawn": [sender("bonus", a), sender("base", b)],
        "join": {"call": "$join", "args": [channel("base"), channel("bonus")]},
    }
    product = ["mul", ["field", a, "wins"], ["field", a, "points"]]
    changes = [
        function("bonus", [pair], "i64", body=product),
        function("join", ["i64", "i64"], "i64", body=["add", a, b]),
        function("main", [pair, "i64"], "i64", tasks=schedule),
    ]
    cases = [case("bonus", [value], 30), case("join", [12, 30], 42), case("main", [value, 12], 42)]
    save(root / "graph.json", {"changes": changes})
    save(root / "tests.json", {"changes": cases})
    build = run(root, "build", "--locked")
    args = [json.dumps(value), "12"]
    assert run(root, "run", "--locked", "--", *args)["result"] == 42
    assert native(build, *args)[0] == 42
    same(run(root, "build", "--locked"), run(root, "build", "--locked", "--no-cache"))


def margin(root):
    copy_margin(root)
    flags = ["--policy", "critical"]
    first = run(root, "build", *flags)
    assert first["checked"] == 3 and first["obligations"] == 14
    assert first["stats"]["test_executions"] == 10
    assert first["stats"]["parallel_groups"] == 7
    assert native(first, '{"ok":8}', '{"ok":5}')[0] == {"ok": 3}

    def evidence(build):
        with Client(mcp, build["database"], "--structured-only") as agent:
            laws = agent.call("query", id=build["entry"], fields=["obligations"])
            law = next(row for row in laws["obligations"] if row["kind"] == "contract")
            receipt = agent.call("explain", id=law["id"])
            assert receipt["cache_status"] == "current"
            return receipt["identity"], receipt["inputs"], receipt["output"]

    original = evidence(first)
    # Revise the score error code and its exact contract in this private
    # copy. The projected validity law and margin's proof inputs stay fixed.
    for name in ("graph.json", "contracts.json", "tests.json"):
        file = root / name
        assert "-3" in file.read_text()
        file.write_text(file.read_text().replace("-3", "-30"))
    changed = run(root, "build", *flags, "--locked")
    assert changed["artifact"] != first["artifact"] and changed["tasks"] == first["tasks"]
    assert 0 < changed["stats"]["solver_checks"] < first["stats"]["solver_checks"]
    assert changed["stats"]["compilation_executions"] == 1
    assert changed["stats"]["test_executions"] == 9
    assert evidence(changed) == original
    assert native(changed, '{"ok":1000}', '{"ok":5}')[0] == {"error": -30}
    same(
        run(root, "build", *flags, "--locked"), run(root, "build", *flags, "--locked", "--no-cache")
    )

    # Cancellation does not discharge a Result already supplied by the
    # caller. With early propagation a failed first job skips argument 1.
    invalid = root / "discard"
    invalid.mkdir()
    run(invalid, "init", "--template", "command", "--checked")
    source = read(root / "graph.json")
    jobs = source["changes"][-1]["args"]["payload"]["tasks"]["spawn"]
    for job in jobs:
        job["cancel_on_error"] = True
    source["changes"][1] = function(
        "difference",
        ["i64", "i64"],
        {"ok": "i64", "error": "i64"},
        body=["ok", "i64", ["sub", ["arg", 0], ["arg", 1]]],
    )
    save(invalid / "graph.json", source)
    tests = [
        case("score", [{"ok": 1}], {"ok": 1}),
        case("difference", [8, 5], {"ok": 3}),
        case("main", [{"ok": 8}, {"ok": 5}], {"ok": 3}),
    ]
    save(invalid / "tests.json", {"changes": tests})
    for args in ([], ["--no-cache"]):
        failure = run(invalid, "obligations", *args, failed=True)
        # Both ordinary and policy-checked programs must handle the caller's
        # Result. This is now rejected during type checking, before the
        # application can construct a join obligation.
        problem = failure["diagnostics"][0]
        assert problem["error"] == "unchecked_result", failure
        assert problem["location"]["field"] == "body", problem
        assert "every path" in problem["message"], problem


def capacity(root):
    run(root, "init", "--template", "command", "--checked")
    a = ["arg", 0]
    relay = {"array": "i64", "length": 64}
    values = list(range(64))
    full = {
        "format": "graphc.tasks/1",
        "workers": 8,
        "deadline_ms": 5000,
        "channel_bytes": 8192,
        "spawn": [
            {
                "channel": f"relay{i}",
                "call": "$copy",
                "args": [channel(f"relay{i - 1}") if i else a],
            }
            for i in range(16)
        ],
        "join": {"call": "$copy", "args": [channel("relay15")]},
    }
    source = [
        function("copy", [relay], relay, body=a),
        function("main", [relay], relay, tasks=full),
    ]
    cases = [case(name, [values], values) for name in ("copy", "main")]
    save(root / "graph.json", {"changes": source})
    save(root / "tests.json", {"changes": cases})
    chain = run(root, "build")
    assert chain["tasks"]["channel_bytes"] == 8192
    assert chain["stats"]["tasks_started"] == 17 and chain["stats"]["parallel_groups"] == 0
    assert native(chain, json.dumps(values)) == (
        values,
        {"started": 17, "peak": 1, "cancelled": 0, "skipped": 0},
    )
    with Client(mcp, chain["database"], "--structured-only", "--timeout-ms", "30000") as agent:
        success = agent.call("execute", id=chain["entry"], inputs=[[values]] * 15)
        assert success["results"] == [values] * 15
        assert success["stats"]["tasks_started"] == 255
        assert (
            agent.call("execute", id=chain["entry"], inputs=[[values]] * 16, error=True)["error"]
            == "limit"
        )
    # Eight independent producers can use all worker slots.
    jobs = [{"channel": f"copy{i}", "call": "$copy", "args": [a]} for i in range(8)]
    full["spawn"] = jobs
    full["join"] = {"call": "$sum", "args": [channel(job["channel"]) for job in jobs]}
    total = a
    for i in range(1, 8):
        total = ["add", total, ["arg", i]]
    source = [
        function("copy", ["i64"], "i64", body=a),
        function("sum", ["i64"] * 8, "i64", body=total),
        function("main", ["i64"], "i64", tasks=full),
    ]
    cases = [case("copy", [5], 5), case("sum", [5] * 8, 40), case("main", [5], 40)]
    save(root / "graph.json", {"changes": source})
    save(root / "tests.json", {"changes": cases})
    fanout = run(root, "build", "--locked")
    assert fanout["tasks"]["channel_bytes"] == 64
    assert fanout["stats"]["tasks_started"] == 9 and fanout["stats"]["parallel_groups"] == 1
    assert native(fanout, 5) == (40, {"started": 9, "peak": 8, "cancelled": 0, "skipped": 0})


def spin(n, seed):
    # The zero-input path has no practical normal exit. Cancellation and
    # deadlines must retire this pure worker without waiting for its answer.
    return ["fold", n, n, seed, ["bit_xor", ["mul", ["local", 0], 31], ["local", 1]]]


def compare_serial(agent, entry):
    # Execute the very expression used for verification in an independent
    # unpublished draft. Include signed wraparound and both failure orders.
    payload = agent.call("query", id=entry, fields=["payload"])["payload"]
    del payload["tasks"]
    tx = agent.call("begin")["tx"]
    try:
        args = {"kind": "function", "id": "$reference", "payload": payload}
        edits = [{"op": "graph.create", "args": args}]
        serial = agent.call("batch", tx=tx, changes=edits)["refs"]["reference"]
        rows = [[n] for n in (-(1 << 63), -3, -2, -1, 1, 2, 4, 5, (1 << 63) - 1)]
        scheduled = agent.call("execute", id=entry, inputs=rows)
        reference = agent.call("execute", tx=tx, id=serial, inputs=rows)
        assert reference["results"] == scheduled["results"]
        assert reference["stats"].get("task_groups", 0) == 0
        assert scheduled["stats"]["task_groups"] == len(rows)
    finally:
        agent.call("abort", tx=tx)


def outcomes(root):
    run(root, "init", "--template", "command", "--checked")
    a, b = ["arg", 0], ["arg", 1]
    error = {"record": {"code": "i64", "retry": "bool"}}
    result = {"ok": "i64", "error": error}
    first = {"error": {"code": 11, "retry": True}}
    second = {"error": {"code": 22, "retry": False}}
    # -2 races two errors. -3 races an earlier error with a later guard.
    # -4 reverses them. The declaration order decides each pair.
    delay = ["if", ["lt", a, -1], spin(1000000, a), a]
    guarded = ["error", "i64", ["assert", ["ne", a, -4], ["record", first["error"]]]]
    left = [
        "if",
        ["lt", a, 0],
        ["let", delay, guarded],
        ["ok", error, a],
    ]
    never = ["fold", 16000000, 16000000, a, spin(16000000, ["local", 0])]
    right = [
        "if",
        ["or", ["eq", a, -1], ["eq", a, 0]],
        ["ok", error, never],
        [
            "if",
            ["or", ["eq", a, -4], ["or", ["eq", a, -2], ["eq", a, 2]]],
            ["error", "i64", ["record", second["error"]]],
            ["ok", error, ["assert", ["and", ["ne", a, 3], ["ne", a, -3]], ["add", a, 1]]],
        ],
    ]
    answer = {"ok": {"record": {"count": "i64", "valid": "bool"}}, "error": error}
    join = ["ok", error, ["record", {"count": ["add", a, b], "valid": ["gt", a, b]}]]
    schedule = {
        "format": "graphc.tasks/1",
        "workers": 2,
        "deadline_ms": 2000,
        "spawn": [
            sender("left", a, cancel_on_error=True),
            sender("right", a, cancel_on_error=True),
            sender("double", channel("left"), channel("left")),
        ],
        "join": {"call": "$join", "args": [channel("double"), channel("right")]},
    }
    source = [
        function("left", ["i64"], result, body=left),
        function("right", ["i64"], result, body=right),
        function("double", ["i64", "i64"], "i64", body=["add", a, b]),
        function("join", ["i64", "i64"], answer, body=join),
        function("main", ["i64"], answer, tasks=schedule),
    ]
    good = {"ok": {"count": 16, "valid": True}}
    cases = [
        case("left", [5], {"ok": 5}),
        case("right", [5], {"ok": 6}),
        case("double", [5, 5], 10),
        case("join", [10, 6], good),
        case("main", [5], good),
        case("main", [-1], first),
        case("main", [-2], first),
        case("main", [-3], first),
        case("main", [2], second),
    ]
    save(root / "graph.json", {"changes": source})
    save(root / "tests.json", {"changes": cases})
    build = run(root, "build")
    assert build["stats"]["tasks_cancelled"] >= 1
    assert build["stats"]["tasks_skipped"] >= 3
    assert build["tasks"]["channel_bytes"] == 72
    same(run(root, "build", "--locked"), run(root, "build", "--locked", "--no-cache"))
    for arg, expected in [(5, good), (-1, first), (-2, first), (-3, first), (2, second)]:
        live = run(root, "run", "--locked", "--", str(arg))
        assert live["result"] == expected, live
        value, receipt = native(build, arg)
        assert value == expected, receipt
        if arg == -1:
            assert receipt["cancelled"] == 1 and receipt["skipped"] == 2, receipt
            assert live["stats"]["tasks_cancelled"] == 1
        if arg == 5:
            assert receipt == {"started": 4, "peak": 2, "cancelled": 0, "skipped": 0}
    assert native(build, 0, status=124)[0]["error"] == "timeout"
    run(root, "run", "--locked", "--", "0", error="timeout")
    run(
        root,
        "run",
        build["database"],
        "--root",
        build["entry"],
        "--timeout-ms",
        "250",
        "--",
        "0",
        error="timeout",
    )
    with Client(mcp, Path(build["database"]), "--structured-only") as agent:
        compare_serial(agent, build["entry"])

        def execute(**kw):
            return agent.call("execute", id=build["entry"], **kw)

        batch = execute(inputs=[[-1], [5], [-2], [2]])
        assert batch["results"] == [first, good, first, second]
        assert batch["stats"]["task_groups"] == 4 and batch["stats"]["jit_links"] == 1
        assert execute(inputs=[[5]] * 65, error=True)["error"] == "limit"
        jobs = agent.call("query", id=build["entry"], fields=["tasks"])["tasks"]["spawn"]
        for arg, job in ((-4, jobs[0]), (3, jobs[1])):
            failure = execute(inputs=[[5], [arg]], error=True)
            assert failure["error"] == "assertion" and "results" not in failure, failure
            standalone = native(build, arg, status=2)[0]
            assert standalone["error"] == "assertion" and standalone["site"] > 0
            assert failure["node"] == standalone["node"] == job["call"]
    # A blocked standalone task must be gone when its parent returns from cancellation.
    server = subprocess.Popen(
        [build["binary"], "0"], stdout=subprocess.PIPE, stderr=subprocess.PIPE
    )
    try:
        children = set()
        deadline = time.monotonic() + 1.8
        while not children and time.monotonic() < deadline:
            proc = Path(f"/proc/{server.pid}/task/{server.pid}/children")
            if proc.is_file():
                children.update(map(int, proc.read_text().split()))
            else:
                rows = subprocess.check_output(["ps", "-A", "-o", "pid=,ppid="], text=True)
                children.update(
                    int(pid)
                    for pid, ppid in map(str.split, rows.splitlines())
                    if int(ppid) == server.pid
                )
        assert children
        server.terminate()
        out, err = server.communicate(timeout=5)
        assert server.returncode == 130 and not out and json.loads(err)["error"] == "cancelled"
        for pid in children:
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                continue
            raise AssertionError(f"unreaped task {pid}")
    finally:
        if server.poll() is None:
            server.terminate()
            server.wait(timeout=5)


if __name__ == "__main__":
    os.environ.pop("GRAPHC_PACKAGES", None)
    for check in (discovery, starter, imports, margin, capacity, outcomes, differential):
        with tempfile.TemporaryDirectory() as work:
            check(Path(work))
