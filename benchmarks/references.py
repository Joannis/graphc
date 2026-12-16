#!/usr/bin/env python3
"""Measure reference spelling over MCP with identical program identities."""

import argparse
import json
import sys
import tempfile
from pathlib import Path

import tiktoken

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import Client, function


def program(count, bindings=None):
    """A chain of unary functions with a direct test at every level."""

    def ref(key):
        return bindings[key] if bindings is not None else "$" + key

    changes = []
    arg = ["arg", 0]
    for i in range(count):
        subject = ref(f"f{i}")
        operand = ["call", ref(f"f{i - 1}"), arg] if i else arg
        changes.append(
            {
                "op": "graph.create",
                "args": {
                    "kind": "function",
                    "id": subject,
                    "payload": function(["add", operand, 1]),
                },
            }
        )
        changes.append(
            {
                "op": "graph.add_test",
                "args": {"subject": subject, "id": ref(f"t{i}"), "args": [0], "expected": i + 1},
            }
        )
    return changes


def counters(agent):
    return {
        "request_bytes": agent.request_bytes,
        "response_bytes": agent.response_bytes,
        "request_tokens": agent.request_tokens,
        "response_tokens": agent.response_tokens,
    }


def measure(agent, start):
    return {k: v - start[k] for k, v in counters(agent).items()}


def trial(binary, encoding, count, mode, bindings=None):
    with (
        tempfile.TemporaryDirectory() as work,
        Client(
            binary,
            Path(work) / "batch.sqlite",
            "--structured-only",
            tokenizer=encoding,
        ) as agent,
    ):
        tx = agent.call("begin")["tx"]
        start = counters(agent)
        request = {"changes": program(count, bindings)}
        plan = None
        if mode in ("repeat", "stage_review"):
            plan = agent.call("preview", tx=tx, limit=1, **request)
        if mode == "stage_review":
            assembled = agent.call("stage_review", tx=tx, review=plan["review"])
            ids = plan.get("refs", bindings)
        else:
            if plan:
                request["if_review"] = plan["review"]
                if "refs" in plan:
                    request["refs"] = plan["refs"]
            if mode == "summary":
                request["summary_only"] = True
            assembled = agent.call("batch", tx=tx, **request)
            ids = assembled.get("refs", bindings)
        data = measure(agent, start)
        if plan:
            assert assembled["snapshot"] == plan["snapshot"]
        if mode in ("summary", "stage_review"):
            assert assembled["change_count"] == 2 * count and "changes" not in assembled
        # Exclude execution and transaction setup/teardown from the measurement.
        result = agent.call("execute", tx=tx, id=ids[f"f{count - 1}"], args=[0])
        assert result["result"] == count
        return ids, assembled["snapshot"], data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--functions", type=int, default=16)
    parser.add_argument("--runs", type=int, default=5)
    options = parser.parse_args()
    if not 1 <= options.functions <= 128 or options.runs < 1:
        parser.error("use 1..128 functions and a positive run count")
    encoding = tiktoken.get_encoding("o200k_base")
    binary = options.bin / "graph-mcp"
    for i in range(options.runs):
        for mode in ("batch", "summary", "repeat", "stage_review"):
            settings = (binary, encoding, options.functions, mode)
            bindings, snapshot, named = trial(*settings)
            _, explicit, direct = trial(*settings, bindings)
            assert snapshot == explicit
            print(
                json.dumps(
                    {
                        "format": 2,
                        "workload": "references",
                        "run": i + 1,
                        "functions": options.functions,
                        "mode": mode,
                        "snapshot": snapshot,
                        "names": named,
                        "explicit": direct,
                    }
                ),
                flush=True,
            )


if __name__ == "__main__":
    main()
