"""Interrupt executable journals and their recovery at every storage action."""
import argparse
from pathlib import Path
import tempfile

from flow import create, trace
from service import Client
from specializations import a, b, stage


def array(item, n):
    return {"array": item, "length": n}


def main(tools, root):
    db = root / "persistence.sqlite"
    mcp = tools / "graph-mcp"
    flags = ["--allow-spec-changes"]
    disk = array("i64", 5)
    pair = array("i64", 2)
    blank = [0] * 5
    with Client(mcp, db, *flags) as client:
        call = client.call
        guide = call("describe", topic="crash_consistency")
        action = guide["action"]

        def op(name, **args):
            return ["variant", action, name, args]

        def write(index, value):
            return op("write", index=index, value=value)

        def flush(index):
            return op("flush", index=index)

        ack, sync, nop = (op(name) for name in ("ack", "sync", "nop"))

        def writer(name, *plan, cell="i64"):
            return create(name, [cell, disk], array(action, len(plan)), ["array", *plan], effects=[])

        def recover(name, *plan):
            return create(name, [disk], array(action, len(plan)),
                          ["if", ["eq", ["at", a, 2], 1], ["array", *plan],
                           ["array", *([nop] * len(plan))]], effects=[])

        def read(index):
            return ["at", a, index]

        log = [write(3, a), write(4, a), sync, write(2, 1), flush(2), ack]
        data = [write(0, a), write(1, a), sync]
        clear = [write(2, 0), flush(2)]
        replay = [write(0, read(3)), write(1, read(4)), sync]
        safe = [*replay, *clear]
        bad = [replay[0], *clear, *replay[1:]]
        journal = [*log, *data, *clear]
        init = ["eq", read(2), 0]
        marked = ["if", a, 1, 0]
        # Recovery chooses to publish a new logical state without making that
        # decision durable. Its next invocation would choose the old value.
        decide = [write(2, 0), flush(2), write(0, 1)]
        small = array("i16", 1)
        narrow = {"variant": {**action["variant"], "write": {"index": "i64", "value": "i16"}}}
        changes = [
            create("smallWrite", ["i16", small], array(narrow, 2),
                   ["array", ["variant", narrow, "write", {"index": 0, "value": a}],
                    ["variant", narrow, "sync", {}]], effects=[]),
            create("smallObserve", [small], "i16", read(0), effects=[]),
            create("smallSpec", ["i16", "i16"], "i16", a, effects=[]),
            create("observe", [disk], pair, ["array", read(0), read(1)], effects=[]),
            create("spec", ["i64", pair], pair, ["array", a, a], effects=[]),
            writer("journal", *journal),
            writer("noCommitFlush", *log[:4], ack, *data, *clear),
            writer("noLogSync", *log[:2], *log[3:], *data, *clear),
            writer("split", *data), writer("twice", ack, ack),
            writer("outside", write(-1, a)), writer("wrong", nop),
            recover("replay", *safe), recover("bad", *bad), recover("publish", *decide),
            recover("wrongAck", ack),
            create("guard", [disk], array(action, 1), ["assert", init, ["array", nop]], effects=[]),
            create("first", [disk], "i64", read(0), effects=[]),
            create("set", ["i64", "i64"], "i64", a, effects=[]),
            create("setBit", ["bool", "i64"], "i64", marked, effects=[]),
            writer("single", write(0, a), flush(0)),
            writer("bit", write(0, marked), flush(0), cell="bool"),
            writer("pending", write(0, a)),
            writer("decide", write(2, a), write(0, a), sync),
            writer("overwritten", write(0, -777), write(0, a), sync),
            writer("firstOnly", write(0, ["if", ["eq", ["at", b, 0], 0], a, 0]), sync),
            create("output", [disk], pair, trace("!", ["array", read(0), read(1)]), effects=["output"]),
            create("bounded", ["i64", disk], {"vector": action, "capacity": 4},
                   ["vector", action, 4, write(0, a), sync], effects=[]),
        ]
        ids = stage(call, changes)
        base = {"initial": blank, "observe": ids["observe"], "specification": ids["spec"],
                "requests": [0, 1], "recover": ids["replay"]}
        simple = {"initial": blank, "observe": ids["first"], "specification": ids["set"],
                  "requests": [1, 258, -1]}

        def check(name="journal", req=base, **options):
            return call("verify_crash_consistency", id=ids[name], verbose=True,
                        request={**req, **options})

        proof = check(repeat=True)
        assert proof["status"] == "proven" and proof["format"] == guide["format"], proof
        assert proof["complete"] and proof["recovery_states"] > proof["live_states"] > 1
        assert proof["peak_images"] >= 4 and proof["cuts"] > proof["states"]
        assert not proof["all_requests"] and proof["stats"]["jit_links"] == 0
        warm = check(repeat=True)
        assert warm["artifact"] == proof["artifact"] and not warm["stats"]["query_executions"]
        assert call("explain", id=ids["journal"], query="verify_crash_consistency",
                    request={**base, "repeat": True})["cache_status"] == "current"
        by_byte = check(repeat=True, atomic_bytes=1)
        assert by_byte["status"] == "proven" and by_byte["artifact"] != proof["artifact"]
        assert by_byte["stats"]["queries"]["finite_step"]["reused"]
        for name in ("split", "noCommitFlush", "noLogSync"):
            lost = check(name)
            assert lost["reason"] == "invalid_recovery", lost
        interrupted = check(recover=ids["bad"])
        assert interrupted["status"] == "disproven", interrupted
        witness = interrupted["counterexample"]
        assert witness["observed"] == [1, 0] and witness["expected"] == [[0, 0], [1, 1]], witness
        edges = witness["trace"]
        assert [x["phase"] for x in edges] == ["write", "recover", "recover"], edges
        assert check(recover=ids["bad"], trace_offset=1)["counterexample"]["trace"] == edges[1:]
        # Replay the stored witness against compiled code in separate workers.
        current = blank
        for edge in edges:
            assert current == edge["start"]
            writing = edge["phase"] == "write"
            inputs = [edge["request"], current] if writing else [current]
            plan = call("execute", id=ids["journal" if writing else "bad"], args=inputs)["result"]
            visible, stable = current[:], current[:]
            for op_value in plan[:edge["cut"]]:
                if "write" in op_value:
                    pair_value = op_value["write"]
                    visible[pair_value["index"]] = pair_value["value"]
                if "flush" in op_value:
                    i = op_value["flush"]["index"]
                    stable[i] = visible[i]
                if "sync" in op_value:
                    stable = visible[:]
            if "surviving" in edge:
                current = edge["surviving"]
                assert all(x in (y, z) for x, y, z in zip(current, stable, visible))
            else:
                assert edge["returned"] and visible[:2] == witness["observed"]

        assert check("wrong")["reason"] == "wrong_update"
        assert check("outside")["reason"] == "cell_index"
        assert check("twice")["reason"] == "unexpected_ack"
        assert check(recover=ids["wrongAck"])["reason"] == "unexpected_ack"
        assert check(recover=ids["guard"])["counterexample"]["guard"] == "assertion"
        assert check(observe=ids["output"])["status"] == "unsupported"
        assert check("single", simple, repeat=True)["status"] == "proven"
        assert check("bounded", simple)["status"] == "proven"
        assert check("bit", simple, specification=ids["setBit"], requests=[True, False])["all_requests"]
        assert check("bit", {"initial": blank, "observe": ids["first"],
                            "specification": ids["setBit"]})["request_count"] == 2
        assert check("pending", simple)["reason"] == "invalid_recovery"
        assert check("firstOnly", simple)["status"] == "proven"
        assert check("firstOnly", simple, repeat=True)["status"] == "disproven"
        small_request = {"initial": [0], "requests": [-32767], "observe": ids["smallObserve"],
                         "specification": ids["smallSpec"]}
        assert check("smallWrite", small_request)["status"] == "proven"
        narrow_torn = check("smallWrite", small_request, atomic_bytes=1)
        assert narrow_torn["counterexample"]["observed"] == -32768
        torn = check("single", simple, atomic_bytes=1, requests=[258])
        assert torn["counterexample"]["observed"] in (2, 256)
        assert check("overwritten", simple)["counterexample"]["observed"] == -777
        undone = check("decide", simple, requests=[1], recover=ids["publish"])
        assert undone["reason"] == "invalid_recovery", undone
        assert undone["counterexample"]["trace"][-2]["returned"]
        for option in ("max_states", "max_images", "max_transitions"):
            cut = check(**{option: 1})
            assert cut["status"] == "unknown" and cut["reason"] == option
            assert not cut["complete"] and not cut["reusable"]
        for bad_options in ({"atomic_bytes": 3}, {"atomic_bytes": 9}, {"requests": []},
                            {"initial": [1]}, {"observe": ids["first"]}, {"recover": ids["set"]},
                            {"max_states": 0}, {"unknown": 1}):
            call("verify_crash_consistency", id=ids["journal"], request={**base, **bad_options}, error=True)
        tx = call("begin")["tx"]
        call("mutate", id=ids["replay"], tx=tx, body=recover("changed", *bad)["args"]["payload"]["body"])
        edited = call("verify_crash_consistency", id=ids["journal"], tx=tx, request={**base, "repeat": True})
        assert edited["status"] == "disproven" and edited["recover"] != proof["recover"]
        assert edited["writer"] == proof["writer"]
        call("abort", tx=tx)
    with Client(mcp, db, *flags, "--no-cache") as client:
        fresh = client.call("verify_crash_consistency", id=ids["journal"], request={**base, "repeat": True})
        assert fresh["artifact"] == proof["artifact"] and not fresh["stats"]["query_reused"]
        failed = client.call("verify_crash_consistency", id=ids["journal"],
                             request={**base, "recover": ids["bad"]})
        assert failed["artifact"] == interrupted["artifact"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
