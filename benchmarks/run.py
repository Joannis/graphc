#!/usr/bin/env python3
"""Emit one JSON line per measurement. Each size / topology / job count uses a fresh process."""
import argparse
import itertools
from pathlib import Path
import subprocess

SHAPES = ["chain", "tree", "shared", "fanout", "recursive"]
EVIDENCE_SHAPES = ["pairs", "fanout"]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--bin", type=Path, default=Path("build/release"))
parser.add_argument("--sizes", nargs="+", type=int)
parser.add_argument("--shapes", choices=SHAPES + ["pairs"], nargs="+")
parser.add_argument("--jobs", nargs="+", type=int, default=[4])
parser.add_argument("--mode", choices=["graph", "pipeline", "authoring", "evidence"], default="pipeline")
config = parser.parse_args()
every = config.mode == "evidence"
sizes = config.sizes or ([96, 768, 3072] if every else [100, 1000, 10000, 100000])
allowed = EVIDENCE_SHAPES if every else SHAPES
shapes = config.shapes or allowed
if any(shape not in allowed for shape in shapes):
    parser.error(f"{config.mode} supports {', '.join(allowed)}")
if every and any(n % 6 or not 12 <= n <= 999996 for n in sizes):
    parser.error("evidence sizes must be multiples of six between 12 and 999996")
for n, shape, jobs in itertools.product(sizes, shapes, config.jobs):
    subprocess.run([config.bin / "graph-bench", str(n), shape, str(jobs), config.mode], check=True)
