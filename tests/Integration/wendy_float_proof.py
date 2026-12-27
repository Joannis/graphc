"""Reproduce the verified-to-timeout boundary for finite f64 telemetry arithmetic."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

FILE = Path(__file__).resolve()
sys.path.insert(0, str(FILE.parents[2] / "examples"))
from agent import Client, contract


def verify(binary, spec, edit, solver=()):
    flags = ("--policy", "tested", "--allow-spec-changes", "--no-cache", "--structured-only", *solver)
    with tempfile.TemporaryDirectory(prefix="graphc-affine-proof-") as work:
        with Client(binary, Path(work) / "scratch.sqlite", *flags) as client:
            call = client.call
            tx = call("begin")["tx"]
            fn = call("create", tx=tx, kind="function", name=spec["entry"],
                      payload={"interface": spec["interface"], "effects": [], "body": edit["body"]})["id"]
            call("create", tx=tx, kind="contract", payload=contract(fn, edit["ensures"]))
            for sample in spec["tests"]:
                call("add_test", tx=tx, subject=fn, **sample)
            reply = client.rpc("tools/call", {"name": "graph.verify", "arguments": {"tx": tx}})
            result = reply["structuredContent"]
            assert result["stats"]["test_executions"] == len(spec["tests"]), result
            call("abort", tx=tx)
    return {
        "ok": result["ok"],
        "cases": result["stats"]["test_executions"],
        "limitations": [{"status": item["status"], "reason": item.get("details", {}).get("reason")}
                        for item in result["results"]],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True, help="directory containing graph-mcp")
    parser.add_argument("--diagnose", action="store_true", help="compare the default and extended solver")
    args = parser.parse_args()
    fixture = json.loads(FILE.with_suffix(".json").read_text())
    binary = args.bin / "graph-mcp"
    baseline = verify(binary, fixture["spec"], fixture["edit"])
    report = {"default": baseline}
    if args.diagnose:
        extended = verify(binary, fixture["spec"], fixture["edit"],
                          ("--solver-ms", "45000", "--solver-rlimit", "75000000"))
        report["extended"] = extended
        print(json.dumps(report, sort_keys=True))
        return 0 if extended["ok"] else 1
    print(json.dumps(report, sort_keys=True))
    return 0 if baseline["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
