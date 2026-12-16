#!/usr/bin/env python3
"""Emit one JSON line per measurement. Each size / topology / job count uses a fresh process."""
import argparse
import itertools
from pathlib import Path
import subprocess

SHAPES = ["chain", "tree", "shared", "fanout", "recursive"]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--bin", type=Path, default=Path("build/release"))
parser.add_argument("--sizes", nargs="+", type=int, default=[100, 1000, 10000, 100000])
parser.add_argument("--shapes", choices=SHAPES, nargs="+", default=SHAPES)
parser.add_argument("--jobs", nargs="+", type=int, default=[4])
parser.add_argument("--mode", choices=["graph", "pipeline", "authoring"], default="pipeline")
config = parser.parse_args()
for n, shape, jobs in itertools.product(config.sizes, config.shapes, config.jobs):
    subprocess.run([config.bin / "graph-bench", str(n), shape, str(jobs), config.mode], check=True)
