#!/usr/bin/env python3
"""Measure the same real MCP workflow with and without text fallback."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

import tiktoken

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import demo

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--bin", type=Path, default=Path("build/release"))
parser.add_argument("--runs", type=int, default=5)
options = parser.parse_args()
if options.runs < 1:
    parser.error("runs must be positive")
encoding = tiktoken.get_encoding("o200k_base")
for i in range(options.runs):
    for compact in (False, True):
        with tempfile.TemporaryDirectory() as work:
            result = demo(options.bin / "graph-mcp", Path(work) / "sample.sqlite",
                          encoding, structured_only=compact)
        assert result["result"] == 42 and result["commit_stats"]["query_executions"] == 0
        print(json.dumps({"format": 1, "workload": "mcp", "run": i + 1,
                          "structured_only": compact, "bytes": result["mcp_wire_bytes"],
                          "tokens": result["mcp_wire_tokens"]}), flush=True)
