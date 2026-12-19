"""Publish a source and its derivatives together, then reload a running consumer."""
import argparse
from pathlib import Path
import tempfile

from differentiation import a, b, dual
from flow import create
from live import pins, step
from service import Client
from specializations import stage


def main(tools, root):
    db, mcp = root / "refresh.sqlite", tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    modes = ["reverse", "gradient", "jvp"]
    square = ["mul", a, a]
    cube = ["mul", a, square]
    with Client(mcp, db, *flags) as client:
        call = client.call
        source = stage(call, [create("loss", ["f64"], "f64", square, effects=[])])["loss"]

        def derive(mode, **args):
            return call("differentiate", id=source, request={"mode": mode, "stable": True}, **args)

        original = {m: derive(m) for m in modes}
        for mode, proposal in original.items():
            raw = call("differentiate", id=source, request={"mode": mode})
            assert raw["entry"] != proposal["entry"]
            assert raw["artifact"] == proposal["artifact"]
        assert call("differentiate", id=source, request={"stable": True}) == derive("gradient")
        # A caller cannot use this operation to overwrite a binding with
        # no corresponding publication record, even with an identical body.
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=original["reverse"]["changes"][:1])
        assert derive("reverse", tx=tx, error=True)["error"] == "conflict"
        call("abort", tx=tx)
        stage(call, [change for plan in original.values() for change in plan["changes"]])
        old_dual = original["gradient"]["sources"][source]["dual"]
        jvp = original["jvp"]["entry"]
        assert old_dual != jvp == original["jvp"]["sources"][source]["dual"]
        gradient = original["reverse"]["entry"]
        derivative = ["field", ["call", gradient, a], "d0"]
        pair = {"record": {"action": "f64", "state": "f64"}}
        body = ["let", derivative, step(["add", b, ["local", 0]], ["local", 0])]
        consumer = stage(call, [create("step", ["f64", "f64"], pair, body, effects=[])])["step"]
        active = call("live_start", id=consumer, state=0.0)
        first = call("live_step", **pins(active), event=2.0)
        assert first["state"] == 4.0
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=source, body=cube)
        error = call("execute", tx=tx, id=consumer, args=[2.0, 0.0], error=True)
        assert error["error"] == "differentiation"
        updated = {m: derive(m, tx=tx) for m in modes}
        for mode, plan in updated.items():
            assert plan["entry"] == original[mode]["entry"]
            assert plan["manifest"] == original[mode]["manifest"]
            assert plan["artifact"] != original[mode]["artifact"]
            mutations = {c["args"]["id"]: c["args"]["if_revision"] for c in plan["changes"]
                         if c["op"] == "graph.mutate"}
            assert set(mutations) == {plan["entry"], plan["manifest"]}
        changes = [change for plan in updated.values() for change in plan["changes"]]
        review = call("preview", tx=tx, changes=changes)
        call("stage_review", tx=tx, review=review["review"])
        assert call("batch", tx=tx, changes=changes, error=True)["error"] == "conflict"
        assert call("execute", tx=tx, id=consumer, args=[2.0, 4.0])["result"]["state"] == 16.0
        call("commit", tx=tx)

        pinned = call("live_step", **pins(first), event=2.0)
        assert pinned["state"] == 8.0 and pinned["action"] == 4.0
        preview = call("reload", **pins(pinned), preview=True)
        switched = call("reload", **pins(pinned), if_review=preview["review"])
        assert switched["generation"] == 2 and switched["state"] == 8.0
        final = call("live_step", **pins(switched), event=2.0)
        assert final["state"] == 20.0 and final["action"] == 12.0
        call("live_stop", **pins(final))
        assert call("execute", id=old_dual, args=[dual(2.0, 1.0)])["result"] == dual(4.0, 4.0)
        assert call("execute", id=jvp, args=[dual(2.0, 1.0)])["result"] == dual(8.0, 12.0)

        for mode in modes:
            warm = derive(mode)
            assert not warm["changes"] and not warm["stats"]["query_executions"]
            assert warm["artifact"] == updated[mode]["artifact"]
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=source,
             payload=create("test", ["f64", "f64"], "f64", ["mul", a, b], effects=[])["args"]["payload"])
        assert derive("reverse", tx=tx, error=True)["error"] == "conflict"
        call("abort", tx=tx)
        # Reverting restores the original artifact, reusing the old dual.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=source, body=square)
        restored = derive("gradient", tx=tx)
        assert restored["artifact"] == original["gradient"]["artifact"]
        assert {c["op"] for c in restored["changes"]} == {"graph.mutate"}
        call("abort", tx=tx)

    with Client(mcp, db, *flags, "--no-cache") as client:
        call = client.call
        for mode in modes:
            fresh = derive(mode)
            assert fresh["artifact"] == updated[mode]["artifact"]
            assert not fresh["changes"] and not fresh["stats"]["query_reused"]
        assert call("execute", id=consumer, args=[2.0, 8.0])["result"] == {
            "action": 12.0, "state": 20.0}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
