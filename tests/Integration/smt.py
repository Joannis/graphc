"""SMT-LIB interoperability, paged reads, draft isolation and deterministic re-export."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

cli, server, examples = sys.argv[1:]
sys.path.insert(0, examples)
from agent import Client, ARG, RESULT, contract, function
from replay import check, solve_z3

def run(*args, payload=None, error=False):
    proc = subprocess.run([cli, *args], input=payload, text=True, capture_output=True, timeout=60)
    if error:
        assert proc.returncode == 1 and not proc.stdout, proc
        return json.loads(proc.stderr)
    assert proc.returncode == 0 and not proc.stderr, proc
    return json.loads(proc.stdout)


def export(path, *args):
    result = run("smt", database, path, *args)
    assert result["stats"]["solver_checks"] == 0 and result["stats"]["compilation_executions"] == 0
    header, *rows = [json.loads(line) for line in (path / "manifest.jsonl").read_text().splitlines()]
    assert result["contracts"] == header["contracts"] == len(rows)
    assert result["snapshot"] == header["snapshot"]
    seen = set()
    for item in rows:
        assert set(item["assumptions"]) <= seen
        seen.add(item["contract"])
        for part in ("domain", "violation"):
            data = (path / item[part]["file"]).read_bytes()
            assert len(data) == item[part]["bytes"] and data.endswith(b"(check-sat)\n")
    return result, rows


def contents(path):
    return {f.name: f.read_bytes() for f in path.iterdir()}


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    database = root / "proofs.sqlite"
    assert run("smt", database, root / "absent", error=True)["error"] == "contract"
    assert not (root / "absent").exists()
    applied = run("apply", database, payload=(Path(examples) / "release.json").read_text())
    first, items = export(root / "all")
    leaf, caller = (x["contract"] for x in items)
    assert first["depth_bound"] == 2 and first["stats"]["queries"]["smt"]["nodes"] == [leaf, caller]
    assert items[1]["assumptions"] == [leaf]
    assert items[0]["domain"]["required"] == "sat" and items[0]["violation"]["required"] == "unsat"
    assert run("smt", database, root / "all", error=True)["error"] == "file"
    warm, _ = export(root / "warm", "--snapshot", str(applied["committed"]))
    assert warm["stats"]["query_executions"] == 0
    cold, _ = export(root / "cold", "--no-cache")
    assert cold["stats"]["queries"]["smt"]["executed"] == 2
    assert first["manifest"] == warm["manifest"] == cold["manifest"]
    assert contents(root / "cold") == contents(root / "warm") == contents(root / "all")
    with Client(server, database, "--structured-only") as client:
        call = client.call
        tx = call("begin")["tx"]
        proof = call("create", tx=tx, kind="proof", payload={"contract": caller})["id"]
        call("commit", tx=tx)
        formula = call("smt", id=proof, part="violation")
        assert formula["contract"] == caller and formula["assumptions"] == [leaf]
        assert formula["stats"]["query_executions"] == 0
        assert formula["text"] == (root / "all" / items[1]["violation"]["file"]).read_text()
        assert call("explain", id=caller, query="smt")["cache_status"] == "current"
        assert call("smt", id=caller, part="invalid", error=True)["error"] == "field"
        assert call("smt", id=caller, offset=0, error=True)["error"] == "field"
        assert call("smt", id=caller, part="domain", offset=999999, error=True)["error"] == "range"
        assert call("smt", id=items[0]["subject"], error=True)["error"] == "contract"
        tx = call("begin")["tx"]
        fn = call("create", tx=tx, kind="function", payload=function(ARG))["id"]
        bad = call("create", tx=tx, kind="contract",
                   payload=contract(fn, ["gt", RESULT, ARG]))["id"]
        invalid = call("smt", tx=tx, id=bad, part="violation")
        assert invalid["stats"]["solver_checks"] == 0
        assert call("evidence", tx=tx, id=bad)["items"][0]["status"] == "not_evaluated"
        if shutil.which("z3"):
            assert solve_z3(invalid["text"]) == "sat"
        assert not call("commit", tx=tx, error=True)["ok"]
        call("abort", tx=tx)
        assert call("smt", id=bad, error=True)["error"] == "missing_node"

    subset, rows = export(root / "leaf", "--root", leaf)
    assert subset["contracts"] == 1 and rows == items[:1]
    closure, rows = export(root / "closure", "--root", proof)
    assert closure["root"] == proof and rows == items

    population = run("apply", database, payload=(Path(examples) / "popcount.json").read_text())
    current, rows = export(root / "combined")
    large = next(row for row in rows if row["contract"] not in (leaf, caller))
    with Client(server, database, "--structured-only") as client:
        chunks = []
        next_byte = 0
        while True:
            result = client.call("smt", snapshot=population["committed"], id=large["contract"],
                                 part="violation", offset=next_byte)
            assert result["offset"] == next_byte
            assert result["stats"]["query_executions"] == 0
            chunks.append(result["text"])
            assert 0 < len(chunks[-1]) <= 32768
            if "next" not in result:
                break
            next_byte = result["next"]
        assert len(chunks) >= 2
        assert "".join(chunks) == (root / "combined" / large["violation"]["file"]).read_text()
    if shutil.which("z3"):
        assert check(root / "combined", solve_z3)["checks"] == 6
        failed = check(root / "combined", lambda script: "unknown")
        assert not failed["ok"] and failed["observed"] == "unknown"
        assert not check(root / "combined", lambda script: "unsat")["ok"]
        assert not check(root / "combined", lambda script: "sat")["ok"]
