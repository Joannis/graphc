#!/usr/bin/env python3
"""Measure the same MCP workflow across result formats and tool catalogs."""
import argparse
import json
import sys
import tempfile
from itertools import product
from pathlib import Path

import tiktoken

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import demo

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--bin", type=Path, default=Path("build/release"))
parser.add_argument("--runs", type=int, default=5)
parser.add_argument("--compare-selection", action="store_true", help="also measure a selected catalog")
options = parser.parse_args()
if options.runs < 1:
    parser.error("runs must be positive")
encoding = tiktoken.get_encoding("o200k_base")
selections = (False, True) if options.compare_selection else (False,)
for i in range(options.runs):
    for selected, compact in product(selections, (False, True)):
        with tempfile.TemporaryDirectory() as work:
            result = demo(options.bin / "graph-mcp", Path(work) / "sample.sqlite",
                          encoding, structured_only=compact, selected_tools=selected)
        assert result["result"] == 42 and result["commit_stats"]["query_executions"] == 0
        print(json.dumps({"format": 1, "workload": "mcp", "run": i + 1,
                          "structured_only": compact, "bytes": result["mcp_wire_bytes"],
                          "catalog_tools": result["catalog_tools"], "selected_tools": selected,
                          "tokens": result["mcp_wire_tokens"]}), flush=True)
