"""Dynamic values across authoring, merging, cache reuse, archives and worker guards."""

import argparse
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import ARG, Client

cli = argparse.ArgumentParser()
cli.add_argument("--bin", type=Path, required=True)
tools = cli.parse_args().bin
server = tools / "graph-mcp"
a, b, c = ARG, ["arg", 1], ["arg", 2]
word = {"ref": "$word"}
text = {"string": 8}
values = {"vector": word, "capacity": 4}
maximum = 2**64 - 1


def command(*args, request=None):
    run = subprocess.run(
        [tools / "graphc", *args],
        input=json.dumps(request) if request else "",
        check=False,
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert run.returncode == 0 and not run.stderr, (args, run.stderr, run.stdout[:1500])
    return json.loads(run.stdout)


def create(name, kind, payload):
    return {
        "op": "graph.create",
        "args": {"id": "$" + name, "name": name, "kind": kind, "payload": payload},
    }


def function(name, params, result, body, effects=()):
    return create(
        name,
        "function",
        {"interface": {"params": params, "result": result}, "effects": effects, "body": body},
    )


def seed(call):
    assert call("describe")["wire"] == 2
    description = call("describe", topic="function")
    assert "vector" in description["types"]
    assert "rem" in description["integer_only"] and "rem" not in description["numeric"]
    assert text in call("describe", topic="types")["descriptors"]
    nodes = [
        function("window", [text, "i64", "i64"], text, ["slice", a, b, c]),
        function("join", [text, {"string": 12}], text, ["concat", a, b]),
        function("update", [text, "i64", "i64"], text, ["put", a, b, c]),
        function("extend", [text, "i64"], text, ["append", a, b]),
        function("read", [text, "i64"], "i64", ["at", a, b]),
        function("appendValue", [values, word], values, ["append", a, b]),
        function("seed", [], values, ["vector", word, 4, ["cast", word, 1], ["cast", word, 2]]),
        function("constant", [], values, ["const", "$table"]),
        function("cash", [], text, ["literal", text, "$word"]),
        function("scale", ["f64"], "f64", ["mul", a, 2.0]),
        function("bare", [], "u64", maximum),
        function(
            "strict",
            [text, "i64"],
            text,
            ["let", ["emit", 65], ["append", a, ["div", 100, b]]],
            ["output"],
        ),
        function("unicode", ["i64", "i64"], text, ["string", 8, a, ["div", 99, b]]),
        create(
            "table",
            "constant",
            {"format": "graphc.constant/2", "resources": {"type": values, "value": [0, maximum]}},
        ),
        create("word", "type", {"format": "graphc.type/1", "layout": "u64"}),
    ]
    tx = call("begin")["tx"]
    plan = call("preview", tx=tx, changes=nodes)
    ids = plan["refs"]
    call("stage_review", tx=tx, review=plan["review"])
    call("add_test", tx=tx, subject=ids["constant"], args=[], expected=[0, maximum])
    call("add_test", tx=tx, subject=ids["scale"], args=[1.25], expected=2.5)
    result = call("commit", tx=tx)
    assert result["stats"]["test_executions"] == 2
    assert call("execute", id=ids["cash"], args=[])["result"] == "$word"
    assert call("execute", id=ids["bare"], args=[])["result"] == maximum
    meta = call("query", id=ids["seed"], fields=["resolved_interface", "dependencies"])
    assert meta["dependencies"] == [{"kind": "layout", "target": ids["word"]}]
    assert meta["resolved_interface"]["result"] == {"vector": "u64", "capacity": 4}
    return ids


def dynamic(call, ids):
    rng = random.Random(48722)
    alphabet = ["a", "λ", "\0", "\n", "☃", "🪸", "å", "e", "\u0301", "\U00020000", "\U0010ffff"]
    samples = ["", "e\u0301", "é", "🏳️‍🌈", "".join(alphabet[:8])]
    samples.extend("".join(rng.choices(alphabet, k=rng.randrange(9))) for _ in range(75))
    windows, joined, updated, appended, read, numbers = [], [], [], [], [], []
    for s in samples:
        start = rng.randint(0, len(s))
        count = rng.randint(0, len(s) - start)
        windows.append(([s, start, count], s[start : start + count]))
        windows.append(([s, len(s), 0], ""))
        joined.append(([s[:start], s[start:]], s))
        ch = rng.choice(alphabet)
        if s:
            i = rng.randrange(len(s))
            updated.append(([s, i, ord(ch)], s[:i] + ch + s[i + 1 :]))
            read.append(([s, i], ord(s[i])))
        if len(s) < 8:
            appended.append(([s, ord(ch)], s + ch))
        prefix = [rng.getrandbits(64) for _ in range(rng.randrange(4))]
        n = rng.getrandbits(64)
        numbers.append(([prefix, n], [*prefix, n]))
    for name, rows in [
        ("window", windows),
        ("join", joined),
        ("update", updated),
        ("extend", appended),
        ("read", read),
        ("appendValue", numbers),
    ]:
        output = call("execute", id=ids[name], inputs=[args for args, _ in rows])
        assert output["results"] == [expected for _, expected in rows], (name, output)
        assert output["stats"]["jit_links"] == 1


def guards(call, ids):
    full = "01234567"
    for name, args, reason, operation in [
        ("window", ["", -1, 0], "bounds", "slice"),
        ("window", ["ab", 1, 2**63 - 1], "bounds", "slice"),
        ("window", ["ab", 0, -1], "bounds", "slice"),
        ("join", ["a", full], "capacity", "concat"),
        ("update", ["", 0, -1], "bounds", "put"),
        ("update", ["a", 0, 0xD800], "unicode", "put"),
        ("extend", [full, 0x110000], "capacity", "append"),
        ("extend", ["a", 0x110000], "unicode", "append"),
        ("read", ["é", 1], "bounds", "at"),
        ("appendValue", [[1, 2, 3, 4], maximum], "capacity", "append"),
        ("scale", [sys.float_info.max], "numeric", "mul"),
        ("strict", [full, 0], "division", "div"),
        ("strict", [full, 1], "capacity", "append"),
        ("unicode", [-1, 0], "division", "div"),
        ("unicode", [0xDFFF, 1], "unicode", "string"),
    ]:
        node = ids[name]
        report = call("execute", id=node, args=args, error=True)
        assert report["error"] == reason and report["node"] == node, report
        assert report["location"]["operation"] == operation and "output" not in report, report
        site = call("expressions", id=node, site=report["site"], depth=0)["items"][0]
        assert site["operation"] == operation and site["path"] == report["location"]["path"]
    for name, args in [
        ("window", [full + "a", 0, 1]),
        ("appendValue", [[-1], 0]),
        ("appendValue", [[1, 2, 3, 4, 5], 0]),
        ("appendValue", [[1.0], 0]),
        ("bare", [maximum]),
    ]:
        assert call("execute", id=ids[name], args=args, error=True)["error"] in ("type", "arity")
    batch = call("execute", id=ids["strict"], inputs=[["", 1], [full, 1]], error=True)
    assert batch["case"] == 1 and batch["error"] == "capacity" and "outputs" not in batch


def invalid(call):
    tx = call("begin")["tx"]
    for result, body in [
        ("i8", ["literal", "i8", 128]),
        ("u64", ["literal", "u64", -1]),
        ("f32", ["literal", "f32", 1e200]),
        ("f64", ["add", 1.0, 1]),
        ("f64", ["rem", 1.0, 1.0]),
        ("f64", ["bit_or", 1.0, 2.0]),
        ("f64", ["cast", "f64", True]),
        ("bool", ["cast", "bool", 1]),
        (text, ["string", 8, True]),
        (text, ["string", 8, *range(9)]),
        (text, ["append", ["string", 8], ["literal", "u8", 1]]),
        (text, ["concat", ["string", 8], ["vector", "i64", 8]]),
        (text, ["slice", ["string", 8], 0, 1.0]),
        ("i64", ["length", ["vector", "f32", 8, 1.0]]),
        ("i64", ["capacity", ["array", 1]]),
    ]:
        payload = function("bad", [], result, body)["args"]["payload"]
        report = call("create", tx=tx, kind="function", payload=payload, error=True)
        assert report["error"] in ("range", "type"), (body, report)
    assert call("diff", tx=tx)["total"] == 0
    call("abort", tx=tx)


def edit(call, tx, node, key, body):
    before = call("expressions", tx=tx, id=node, depth=0)
    call(
        "mutate",
        tx=tx,
        id=node,
        if_revision=before["revision"],
        edits=[{"expression_id": key, "body": body}],
    )


def merge(call, ids):
    node = ids["seed"]
    sites = {row["path"]: row for row in call("expressions", id=node)["items"]}
    assert set(sites) == {"", "/3", "/3/2", "/4", "/4/2"}
    assert sites[""]["capacity"] == 4 and sites["/4"]["operation"] == "cast"
    assert call("expressions", id=node, path="/2", error=True)["error"] == "path"
    old = sites["/4/2"]["expression_id"]
    body = call("query", id=node, fields=["body"])["body"]
    body.insert(3, ["literal", "u64", maximum])
    call("branch", name="longer")
    tx = call("begin", branch="longer")["tx"]
    edit(call, tx, node, sites[""]["expression_id"], body)
    call("commit", tx=tx)
    tx = call("begin")["tx"]
    edit(call, tx, node, old, 77)
    call("merge", tx=tx, source="longer")
    row = call("expressions", tx=tx, id=node, expression_id=old)["items"][0]
    assert row["path"] == "/5/2" and row["value"] == 77
    assert call("execute", tx=tx, id=node, args=[])["result"] == [maximum, 1, 77]
    call("commit", tx=tx)

    # Insertion of a potentially failing floating-point wrapper requires review.
    node = ids["scale"]
    top, _, factor = call("expressions", id=node)["items"]
    assert factor["value"] == 2.0 and factor["operation"] == "literal"
    call("branch", name="guard")
    tx = call("begin", branch="guard")["tx"]
    edit(call, tx, node, top["expression_id"], ["add", ["mul", a, 2.0], ["sub", a, 1.25]])
    call("commit", tx=tx)
    tx = call("begin")["tx"]
    edit(call, tx, node, factor["expression_id"], 4.0)
    before = call("diff", tx=tx)
    conflict = call("merge", tx=tx, source="guard", error=True)
    assert conflict["conflicts"] == [node] and call("diff", tx=tx) == before
    call("abort", tx=tx)
    return old


def exercise(root):
    db = root / "values.sqlite"
    with Client(server, db, "-O2") as client:
        ids = seed(client.call)
        invalid(client.call)
        dynamic(client.call, ids)
        guards(client.call, ids)
        site = merge(client.call, ids)
    with Client(server, db, "--structured-only", "-O2") as client:
        warm = client.call("verify", verbose=True)
        assert warm["stats"]["query_executions"] == 0
        assert warm["stats"]["test_executions"] == 0
        result = client.call("execute", id=ids["seed"], args=[])
        assert result["stats"]["compilation_executions"] == 0
    with Client(server, db, "--structured-only", "-O2", "--no-cache") as client:
        fresh = client.call("verify", verbose=True)
        assert fresh["stats"]["query_reused"] == 0 and fresh["stats"]["test_executions"] == 2
        assert warm["results"] == fresh["results"]
        dynamic(client.call, ids)
        guards(client.call, ids)
    archive, copy = root / "values.gcs", root / "copy.sqlite"
    command("snapshot", "export", db, archive)
    assert b"GCV\x02" in archive.read_bytes()
    restored = command("snapshot", "import", copy, archive)
    assert restored["snapshot"] == warm["snapshot"]
    with Client(server, copy) as client:
        row = client.call("expressions", id=ids["seed"], expression_id=site)["items"][0]
        assert row["path"] == "/5/2"
        assert client.call("execute", id=ids["constant"], args=[])["result"] == [0, maximum]
        assert client.call("execute", id=ids["seed"], args=[])["result"] == result["result"]
    other = root / "other.gcs"
    command("snapshot", "export", copy, other)
    assert other.read_bytes() == archive.read_bytes()


def example(root):
    db = root / "temperatures.sqlite"
    program = json.loads((examples / "temperatures.json").read_text())
    # Allow for software-emulated targets. Keep the same solver settings on
    # reopen so the warm verification tests exactly the same obligation.
    policy = ["--policy", "critical", "--solver-ms", "15000"]
    output = command("apply", db, *policy, request=program)
    assert output["ok"] and output["stats"]["test_executions"] == 3
    assert output["stats"]["test_cases"] == 66 and output["stats"]["solver_checks"] == 1
    warm = command("verify", db, *policy)
    assert warm["ok"] and warm["stats"]["query_executions"] == 0
    assert warm["stats"]["solver_checks"] == warm["stats"]["test_cases"] == 0

    # Transfer the graph separately from its signed evidence. The recipient
    # must resolve every GCV2 revision against its own snapshot.
    archive, copy = root / "temperatures.gcs", root / "consumer.sqlite"
    key, records = root / "private.gckey", root / "records"
    worker = command("cache", "keygen", key)["worker"]
    command("snapshot", "export", db, archive)
    batch = command("cache", "export", db, records, "--sign", key, *policy)
    accepted = command("cache", "import", copy, records, batch["manifest"], "--trust", worker)
    assert accepted["inserted"] == batch["records"] > 0
    restored = command("snapshot", "import", copy, archive, *policy)
    assert restored["snapshot"] == output["snapshot"]
    assert restored["stats"]["query_executions"] == 0
    assert restored["stats"]["query_reused"] == batch["records"]
    cached = command("verify", copy, *policy, "--verbose")
    fresh = command("verify", copy, *policy, "--verbose", "--no-cache")
    assert cached["ok"] and fresh["ok"] and cached["results"] == fresh["results"]
    assert cached["stats"]["query_executions"] == 0 and fresh["stats"]["query_reused"] == 0
    assert fresh["stats"]["test_cases"] == 66 and fresh["stats"]["solver_checks"] == 1

    for extra in [[], ["--no-cache", "-O2"]]:
        for label, numbers in [
            ("København", [-9, 0, 83]),
            ("", []),
            ("🌡" * 12, [-(2**15), 2**15 - 1, 0, 1, 2, 3, 4, 5]),
        ]:
            result = command(
                "run",
                copy,
                "--entry",
                "temperatures",
                *extra,
                "--",
                json.dumps(label),
                json.dumps(numbers),
            )["result"]
            assert result == {"label": label + " °C", "values": [n / 4 for n in numbers]}
            assert all(isinstance(n, float) for n in result["values"])


with tempfile.TemporaryDirectory() as work:
    example(Path(work))
    exercise(Path(work))
