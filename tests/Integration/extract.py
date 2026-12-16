"""Check capture conversion, effect inference, authorization and call bounds via MCP."""
from pathlib import Path
import sys
import tempfile

server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client, function, contract, ARG, RESULT


def uuid(i):
    return f"55000000-0000-4000-8000-{i:012d}"


def arg(i):
    return ["arg", i]


def local(i):
    return ["local", i]


def request(tx, fn, path, **extra):
    return dict(tx=tx, id=fn["id"], path=path, if_revision=fn["revision"],
                name="helper", **extra)


def create(tx, body, params=("i64",), result="i64", effects=(), **extra):
    payload = {"interface": {"params": list(params), "result": result},
               "body": body, "effects": list(effects)}
    return call("create", tx=tx, kind="function", payload=payload, **extra)


def closure(tx):
    rec = {"record": {"flag": "bool", "x": "i64"}}
    # The nested fold keeps its own accumulator, index and enclosing temporary.
    # References to the enclosing outer fold cross three bindings here.
    step = ["let", ["add", local(0), arg(1)],
            ["fold", 2, 2, local(0),
             ["if", ["field", local(5), "flag"],
              ["add", ["add", local(0), ["add", local(1), local(4)]],
               ["add", ["field", local(5), "x"], arg(1)]], local(2)]]]
    body = ["let", ["record", {"flag": True, "x": ARG}],
            ["fold", 3, 3, arg(2), step]]
    fn = create(tx, body, ["i64"] * 3, name="nested", id=uuid(1))
    main = create(tx, ["call", fn["id"], ARG, 3, 7], id=uuid(2))
    case = call("add_test", tx=tx, subject=main["id"], args=[2], expected=55)
    original = call("commit", tx=tx)
    call("branch", name="extract")
    tx = call("begin", branch="extract")["tx"]
    selection = call("expressions", tx=tx, id=fn["id"], operation="let")["items"][1]["path"]
    assert selection == "/2/4"
    edit = request(tx, fn, selection)
    assert call("extract", **edit, helper_id=main["id"], error=True)["error"] == "exists"
    assert call("extract", **request(tx, fn, "/0"), error=True)["error"] == "path"
    plan = call("extract", **edit, preview=True)
    assert not plan["staged"] and plan["contracts_to_review"] == 0
    assert plan["arguments"] == [arg(1), local(0), local(1), local(2)]
    assert plan["interface"] == {"params": ["i64", "i64", "i64", rec], "result": "i64"}
    assert plan["depth_bound"] == 3 and plan["effects"] == []
    helper = plan["helper"]["id"]
    assert call("diff", tx=tx)["total"] == 0
    assert call("query", tx=tx, id=helper, error=True)["error"] == "missing_node"
    stage = call("extract", **edit, helper_id=helper)
    assert stage["staged"] and stage["snapshot"] == plan["snapshot"]
    assert stage["staging_stats"]["query_executions"] == 0
    assert stage["caller"]["id"] == fn["id"] and stage["helper"]["name"] == "helper"
    assert call("extract", **edit, error=True)["error"] == "conflict"
    delta = {row["id"]: row["changes"] for row in call("diff", tx=tx)["items"]}
    assert delta == {fn["id"]: ["implementation", "dependencies"], helper: ["added"],
                     case["id"]: ["evidence_invalidated"]}
    assert call("query", tx=tx, id=fn["id"], fields=["body"])["body"][2][4] == [
        "call", helper, *plan["arguments"]]
    part = call("query", tx=tx, id=helper, fields=["body"])["body"]
    assert part[1] == ["add", arg(1), arg(0)]
    assert part[2][3] == local(0) and part[2][4][3] == local(2)
    assert part[2][4][1] == ["field", arg(3), "flag"]
    data = [[a, b, a - b] for a in range(-4, 5) for b in (-1, 0, 3)]
    before = call("execute", id=fn["id"], inputs=data)["results"]
    after = call("execute", tx=tx, id=fn["id"], inputs=data)["results"]
    assert before == after == [c + 3 * (3*b + 2*a + 1) + 6 for a, b, c in data]
    stats = call("verify", tx=tx, verbose=True)["stats"]
    assert stats["queries"]["run_test"]["nodes"] == [case["id"]]
    assert stats["compilation_executions"] == 0
    commit = call("commit", tx=tx)
    assert commit["stats"]["query_executions"] == 0
    assert call("query", id=fn["id"], fields=[])["revision"] == fn["revision"]
    tx = call("begin")["tx"]
    assert call("merge", tx=tx, source="extract", if_source=commit["committed"])["staged"] == 2
    merged = call("commit", tx=tx)
    assert merged["snapshot"] == commit["snapshot"] != original["snapshot"]
    assert merged["stats"]["query_executions"] == 0


def effects(tx):
    read = create(tx, ["byte", ARG], effects=["input"])
    fn = create(tx, ["if", ["ge", ARG, 0], ["call", read["id"], ARG], -1], effects=["input"])
    site = request(tx, fn, "/2")
    plan = call("extract", **site)
    assert plan["effects"] == ["input"] and plan["depth_bound"] == 3
    assert plan["arguments"] == [ARG]
    assert call("execute", tx=tx, id=fn["id"], input="", args=[-1])["result"] == -1
    assert call("execute", tx=tx, id=fn["id"], input={"hex": "00ff"}, args=[1])["result"] == 255
    constant = call("extract", **request(tx, plan["caller"], "/3"))
    assert constant["effects"] == constant["arguments"] == []
    assert call("execute", tx=tx, id=constant["helper"]["id"], args=[])["result"] == -1
    assert call("extract", **request(tx, read, ""), preview=True)["effects"] == ["input"]
    labels = {"array": {"enum": ["local", "arg"]}, "length": 2}
    literal = create(tx, ["literal", labels, ["arg", "local"]], result=labels)
    lit = call("extract", **request(tx, literal, ""))
    assert lit["arguments"] == []
    assert call("execute", tx=tx, id=literal["id"], args=[0])["result"] == ["arg", "local"]
    call("abort", tx=tx)


def boundaries(tx):
    excessive = create(tx, ["let", 0, ["length", ["array", local(0), *map(arg, range(8))]]],
                       params=["i64"] * 8)
    wide = create(tx, ["let", 0, ["at", ARG, local(0)]],
                  params=[{"array": "i64", "length": 64}])
    for fn in (excessive, wide):
        assert call("extract", **request(tx, fn, "/2"), error=True)["error"] == "signature"
    guard = create(tx, ["assert", ["ge", ARG, 0], ARG])
    assert call("extract", **request(tx, guard, ""), error=True)["error"] == "protected"
    recursive = create(tx, ["if", True, ARG, ["call", uuid(3), ARG]], id=uuid(3))
    assert call("extract", **request(tx, recursive, "/2"), error=True)["error"] == "depth"
    consumer = create(tx, ["call", recursive["id"], ARG])
    assert call("extract", **request(tx, consumer, ""), error=True)["error"] == "depth"
    assert call("search", tx=tx, text="helper")["total"] == 1
    call("abort", tx=tx)
    tx = call("begin")["tx"]
    chain = [{"op": "graph.create", "args": {"kind": "function", "id": uuid(i),
              "payload": function(ARG if i == 100 else ["call", uuid(i-1), ARG])}}
             for i in range(100, 356)]
    nodes = call("batch", tx=tx, changes=chain[:-1])["changes"]
    plan = call("extract", **request(tx, nodes[0], ""), preview=True)
    assert plan["depth_bound"] == 256
    end = call("batch", tx=tx, changes=chain[-1:])["changes"][0]
    for node in (nodes[0], end):
        assert call("extract", **request(tx, node, ""), error=True)["error"] == "depth"
    call("abort", tx=tx)


def protected_contract(tx):
    fn = create(tx, ["add", ARG, 1])
    spec = call("create", tx=tx, kind="contract",
                payload=contract(fn["id"], ["eq", RESULT, ["add", ARG, 1]]))
    call("commit", tx=tx)
    tx = call("begin")["tx"]
    stage = call("extract", **request(tx, fn, ""))
    assert stage["contracts_to_review"] == 1
    failed = call("commit", tx=tx, error=True)
    assert not failed["ok"] and "committed" not in failed
    assert any(r["status"] == "unsupported" for r in failed["results"])
    assert call("query", id=spec["id"], fields=["contract"])["contract"]["assumptions"] == []
    call("abort", tx=tx)


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "extract.sqlite"
    with Client(server, db, "--structured-only", "-O2") as client:
        call = client.call
        for test in (closure, effects, boundaries, protected_contract):
            test(call("begin")["tx"])
        warm = call("verify", verbose=True)
        assert warm["stats"]["query_executions"] == 0
    with Client(server, db, "--no-cache", "-O2") as client:
        fresh = client.call("verify", verbose=True)
        assert fresh["results"] == warm["results"]
        assert fresh["stats"]["query_executions"] > 0
