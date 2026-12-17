#!/usr/bin/env python3
"""Two independent MCP sessions change one function and review the merged result."""

import argparse
import tempfile
from pathlib import Path

from agent import ARG, Client, function


def collaborate(left, right):
    body = ["add", ["mul", ARG, 2], 1]
    tx = left("begin")["tx"]
    fn = left("create", tx=tx, kind="function", name="score", payload=function(body))["id"]
    base = left("commit", tx=tx)["committed"]
    right("branch", name="scale", snapshot=base)

    # Keep the factor's identity even though the other edit will move it.
    draft = left("begin")
    assert draft["base"] == base
    tx = draft["tx"]
    factor = left("expressions", tx=tx, id=fn, path="/1/2", depth=0)
    uid = factor["items"][0]["expression_id"]
    left(
        "mutate",
        tx=tx,
        id=fn,
        if_revision=factor["revision"],
        edits=[{"expression_id": uid, "body": 4}],
    )

    other = right("begin", branch="scale")["tx"]
    right("mutate", tx=other, id=fn, body=["mul", body, 2])
    source = right("commit", tx=other)["committed"]

    left("merge", tx=tx, source="scale", if_source=source)
    delta = left("diff", tx=tx, id=fn)
    change = next(row for row in delta["items"] if row["expression_id"] == uid)
    assert change["before"]["path"] == "/1/2"
    assert change["after"]["path"] == "/1/1/2"
    print(uid, change["before"], "->", change["after"])

    left("add_test", tx=tx, subject=fn, args=[5], expected=42)
    published = left("commit", tx=tx)["committed"]
    result = right("execute", snapshot=published, id=fn, args=[5])["result"]
    assert result == 42
    print(f"Commit {published} passed its test. score(5) = {result}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    server = parser.parse_args().bin / "graph-mcp"
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "scores.sqlite"
        with Client(server, db) as left, Client(server, db) as right:
            collaborate(left.call, right.call)


if __name__ == "__main__":
    main()
