"""Bind reduction laws to complete helper closures and canonical product values."""
import argparse
from functools import partial
from pathlib import Path
import tempfile

from flow import create
from service import Client
from specializations import a, b, declaration, stage

status = {"variant": {"done": {}, "pending": {}}}
row = {"record": {"flags": "u8", "status": status}}


def combine(x, y, helper="$mergeStatus"):
    return ["record", {
        "flags": ["bit_or", ["field", x, "flags"], ["field", y, "flags"]],
        "status": ["call", helper, ["field", x, "status"], ["field", y, "status"]],
    }]


def item(flags, label="pending"):
    return {"flags": flags, "status": {label: {}}}


def main(tools, root):
    db = root / "closures.sqlite"
    mcp = tools / "graph-mcp"
    with Client(mcp, db, "--allow-spec-changes") as session:
        call = session.call
        spec = call("describe", topic="generics")["payload"]
        laws = ["associative", "commutative", "idempotent"]
        spec["parameters"]["F"]["laws"] = laws
        approximate = {"record": {"values": {"array": "f32", "length": 2}}}
        pure = partial(create, effects=[])
        ids = stage(call, [
            declaration("reduce", spec),
            pure("mergeStatus", [status, status], status, ["if", ["is_case", a, "done"], a, b]),
            pure("mergeRow", [row, row], row, combine(a, b)),
            pure("callback", [row, row], row, ["apply", "$mergeRow", a, b]),
            pure("partial", [row, row], row, ["assert", ["is_case", ["field", a, "status"], "done"], a]),
            pure("recursive", [row, row], row, ["call", "$recursive", a, b]),
            pure("approximate", [approximate, approximate], approximate, a),
        ])
        base = dict(T=row, N=3, E=[], F=ids["callback"])

        def instantiate(**extra):
            return call("instantiate", id=ids["reduce"], verbose=True, **extra)

        cold = instantiate(bindings=base)
        assert cold["status"] == "checked" and cold["stats"]["solver_checks"] == 3, cold
        assert [p["law"] for p in cold["laws"]] == laws
        assert len({p["closure"] for p in cold["laws"]}) == 1
        stage(call, cold["changes"])
        args = [[item(1), item(4, "done"), item(1)], item(2)]
        assert call("execute", id=cold["entry"], args=args)["result"] == item(7, "done")
        resized = instantiate(bindings={**base, "N": 2})
        assert resized["laws"] == cold["laws"] and resized["stats"]["solver_checks"] == 0
        guarded = instantiate(bindings={**base, "F": ids["partial"]})
        assert guarded["status"] == "disproven" and not guarded["changes"]
        assert guarded["laws"][0]["counterexample"]["reason"] == "guard"
        for name, carrier in (("recursive", row), ("approximate", approximate)):
            refused = instantiate(bindings={**base, "F": ids[name], "T": carrier})
            assert refused["status"] == "unsupported" and not refused["changes"], refused

        # A first-projection helper is associative but order-sensitive. No
        # type, outer body, template or binding changed. Reuse must still stop.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["mergeStatus"], body=a)
        refused = instantiate(bindings=base, tx=tx)
        assert refused["status"] == "disproven" and not refused["changes"], refused
        ok, failed = refused["laws"]
        assert ok["status"] == "proven" and failed["law"] == "commutative"
        assert failed["revision"] == cold["laws"][1]["revision"]
        assert failed["closure"] != cold["laws"][1]["closure"]
        x, y = failed["counterexample"]["args"]
        actual = call("execute", id=ids["callback"], inputs=[[x, y], [y, x]], tx=tx)["results"]
        assert actual[0] != actual[1], actual
        blocked = call("compile", id=cold["entry"], tx=tx, error=True)
        assert blocked["error"] == "generic", blocked
        assert call("commit", tx=tx, error=True)["diagnostics"][0]["error"] == "generic"
        call("abort", tx=tx)
        warm = instantiate(bindings=base)
        assert warm["artifact"] == cold["artifact"] and not warm["stats"]["solver_checks"]

        # A law-preserving implementation edit refreshes the proof while
        # retaining the entry, binding manifest and already published users.
        tx = call("begin")["tx"]
        call("mutate", tx=tx, id=ids["mergeRow"], body=combine(b, a, ids["mergeStatus"]))
        updated = instantiate(bindings=base, tx=tx)
        assert updated["status"] == "checked" and not updated["changes"]
        assert updated["entry"] == cold["entry"] and updated["stats"]["solver_checks"] == 3
        assert updated["artifact"] != cold["artifact"]
        call("commit", tx=tx)
        assert call("execute", id=cold["entry"], args=args)["result"] == item(7, "done")

    with Client(mcp, db, "--no-cache") as session:
        fresh = session.call("instantiate", id=ids["reduce"], bindings=base)
        assert fresh["artifact"] == updated["artifact"] and fresh["laws"] == updated["laws"]
        assert fresh["stats"]["solver_checks"] == 3 and not fresh["stats"]["query_reused"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
