"""A whole-snapshot refactoring should not require one agent edit per caller."""

import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import ARG, Client, function


def uuid(n):
    return f"fa000000-0000-4000-8000-{n:012d}"


def exercise(server, db, count):
    with Client(server, db, "--structured-only", "--jobs", "2") as agent:
        call = agent.call
        tx = call("begin")["tx"]
        for start in range(0, count, 256):
            page = [
                {
                    "op": "graph.create",
                    "args": {
                        "id": uuid(n),
                        "kind": "function",
                        "payload": function(["add", ["mul", ARG, 2], n]),
                    },
                }
                for n in range(start, min(start + 256, count))
            ]
            call("batch", tx=tx, changes=page, summary_only=True)
        for n in (0, count - 1):
            call("add_test", tx=tx, subject=uuid(n), args=[7], expected=14 + n)
        base = call("commit", tx=tx)["committed"]

        start = agent.sequence
        sent = agent.request_bytes
        groups = call("find", mode="duplicates", snapshot=base)
        assert groups["total"] == 1
        group = groups["items"][0]
        assert group["count"] == group["functions"] == count and group["size"] == 3
        step = {"action": "extract", "group": group["group"], "expect": count, "name": "double"}
        plan = call("refactor", steps=[step], if_base=base, limit=2)
        assert plan["change_count"] == plan["impact"]["compile_candidates"] == count + 1
        assert plan["affected"]["counts"] == {"function": count + 1, "test": 2}
        assert plan["affected"]["next"] == plan["next"] == 2
        helper = plan["steps"][0]["helper"]["id"]
        tx = call("begin")["tx"]
        summary = call("stage_review", tx=tx, review=plan["review"])
        assert "items" not in summary and summary["change_count"] == count + 1
        committed = call("commit", tx=tx)
        assert committed["snapshot"] == plan["snapshot"]
        assert committed["stats"]["test_executions"] == 0
        requests = agent.sequence - start
        size = agent.request_bytes - sent
        assert requests == 5 and size < 2048
        print(f"{count} callers in {requests} MCP requests ({size} request bytes)")
        # Match the final page from the pinned graph without reading call bodies.
        hits = call("find", target=helper, offset=count - 1, limit=1)
        assert hits["total"] == hits["functions_scanned"] == count
        assert hits["items"][0]["id"] == uuid(count - 1) and "next" not in hits
        assert call("find", group=group["group"])["total"] == 1
        assert call("find", group=group["group"], snapshot=base)["total"] == count

        # Stage a diamond with call paths of different lengths and page the callers.
        tx = call("begin")["tx"]
        root, direct, relay, shortcut, deep, unrelated = [uuid(count + n) for n in range(6)]
        bodies = {
            root: ARG,
            direct: ["call", root, ARG],
            relay: ["call", direct, ARG],
            shortcut: ["add", ["call", relay, ARG], ["call", root, ARG]],
            deep: ["call", relay, ARG],
            unrelated: ARG,
        }
        for subject, body in bodies.items():
            call("create", tx=tx, id=subject, kind="function", payload=function(body))
        first = call("find", tx=tx, mode="callers", target=root, limit=2)
        assert first["total"] == 4 and first["next"] == 2
        second = call("find", tx=tx, mode="callers", target=root, offset=first["next"], limit=2)
        assert second["total"] == 4 and "next" not in second
        callers = first["items"] + second["items"]
        assert [(hit["id"], hit["distance"]) for hit in callers] == [
            (direct, 1), (relay, 2), (shortcut, 1), (deep, 3),
        ]
        call("abort", tx=tx)

    with Client(server, db, "--no-cache") as other:
        assert other.call("verify")["stats"]["test_executions"] == 2
        assert other.call("execute", id=uuid(count // 2), args=[9])["result"] == 18 + count // 2


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--count", type=int, default=1024)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        exercise(args.bin / "graph-mcp", Path(work) / "many.sqlite", args.count)
