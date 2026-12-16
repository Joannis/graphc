"""Measure graph discovery on named functions in fresh processes and one MCP session."""

import argparse
import json
import sys
import tempfile
from pathlib import Path
from time import perf_counter_ns

from measure import measure

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from agent import Client


def benchmark(directory, root, info, reference=None):
    db = root / "data" / "program.sqlite"
    metadata = {
        "workload": "discovery",
        "format": 1,
        "nodes": info["nodes"],
        "shape": "chain",
        "snapshot": info["snapshot"],
    }

    def log(phase, metrics, **more):
        print(json.dumps({**metadata, "phase": phase, **metrics, **more}), flush=True)

    name = f"bench.fn.{info['functions'] - 1}"

    def validate(page):
        if (
            page["total"] != 1
            or page["snapshot"] != info["snapshot"]
            or page["items"][0]["id"] != info["subject"]
            or page["items"][0]["name"] != name
        ):
            raise RuntimeError("incorrect search result")

    def cli(binaries, phase, args):
        page, metrics = measure(binaries / "graphc", "call", db, "graph.search", args=args)
        validate(page)
        log(phase, metrics)
        return page

    terms = {"kind": "function", "text": name, "limit": 1}
    previous = cli(reference, "reference", terms) if reference else None
    page = cli(directory, "text", terms)
    if reference and previous != page:
        raise RuntimeError("reference mismatch")
    for mode, text in [("name", name), ("id", info["subject"])]:
        if cli(directory, mode, {**terms, "match": mode, "text": text}) != page:
            raise RuntimeError(f"{mode} mismatch")

    with Client(directory / "graph-mcp", db, "--structured-only") as agent:

        def search(phase, **args):
            start = perf_counter_ns()
            response = agent.call("search", **args)
            log(phase, {"elapsed_ns": perf_counter_ns() - start}, total=response["total"])
            return response

        for phase in ["open", "repeat", "repeat", "repeat"]:
            if search(phase, **terms) != page:
                raise RuntimeError("MCP mismatch")
        if search("uuid", match="id", text=info["subject"]) != page:
            raise RuntimeError("UUID lookup mismatch")
        all_names = search("last_page", text="bench.fn.", offset=info["functions"] - 5, limit=5)
        if (
            all_names["total"] != info["functions"]
            or len(all_names["items"]) != 5
            or "next" in all_names
        ):
            raise RuntimeError("wrong last page")
        draft = agent.call("begin")["tx"]
        agent.call("mutate", tx=draft, id=info["subject"], name="renamed")
        if search("renamed", tx=draft, **terms)["total"] or search("original", **terms) != page:
            raise RuntimeError("draft leaked across views")
        former = search("new_name", tx=draft, match="name", text="renamed")
        if former["items"][0]["id"] != info["subject"]:
            raise RuntimeError("renamed function missing")
        agent.call("abort", tx=draft)
    log("complete", {}, matches_reference=bool(reference))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument(
        "--reference", type=Path, help="earlier graphc for a fresh-process comparison"
    )
    parser.add_argument("--nodes", type=int, default=100000)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        info, metrics = measure(
            options.bin / "graph-bench",
            "seed",
            str(options.nodes),
            "chain",
            root / "data",
            "--names",
        )
        print(
            json.dumps({"format": 1, "workload": "discovery", "phase": "seed", **info, **metrics}),
            flush=True,
        )
        benchmark(options.bin, root, info, options.reference)


if __name__ == "__main__":
    main()
