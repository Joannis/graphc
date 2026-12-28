#!/usr/bin/env python3
"""Check a reviewed decision promise and dispatch a bounded Qwen Fleet repair."""

import argparse
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import uuid
from functools import reduce
from itertools import product
from pathlib import Path

from agent import Client


ROOT = Path(__file__).resolve().parents[1]
TOOL = Path(__file__).resolve().relative_to(ROOT).as_posix()
FIELDS = {"format", "id", "claim", "owner", "scope", "assumptions", "inputs",
          "allow_when", "subject", "implementation"}


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False)


def digest(value):
    return hashlib.sha256(canonical(value).encode()).hexdigest()


def unique_fields(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON field {key!r}")
        result[key] = value
    return result


def read_json(path):
    return decode_json(path.read_bytes())


def decode_json(data):
    return json.loads(data, object_pairs_hook=unique_fields)


def inside_repo(root, path):
    resolved = (root / path).resolve()
    if not resolved.is_relative_to(root):
        raise ValueError(f"path outside the repository: {path}")
    return resolved


def load_promise(path):
    return validate_promise(read_json(path))


def validate_promise(promise):
    if not isinstance(promise, dict) or promise.get("format") not in ("graphc.promise/1", "graphc.promise/2"):
        raise ValueError("expected graphc.promise/1 or graphc.promise/2")
    version_two = promise["format"] == "graphc.promise/2"
    if set(promise) != (FIELDS | {"examples"} if version_two else FIELDS):
        raise ValueError("the promise fields do not match its format version")
    if not isinstance(promise["id"], str) or not re.fullmatch(r"[a-z][a-z0-9-]{0,30}", promise["id"]):
        raise ValueError("id must be a short lower-case identifier")
    for field in ("claim", "owner", "scope"):
        if not isinstance(promise[field], str) or not promise[field].strip():
            raise ValueError(f"provide a nonempty {field}")
    assumptions = promise["assumptions"]
    if not isinstance(assumptions, list) or not all(
        isinstance(item, str) and item.strip() for item in assumptions
    ):
        raise ValueError("assumptions must be a list of nonempty statements")
    inputs = promise["inputs"]
    if not isinstance(inputs, list) or not 1 <= len(inputs) <= 8 or not all(
        isinstance(name, str) and re.fullmatch(r"[a-z][a-z0-9_]{0,62}", name) for name in inputs
    ) or len(set(inputs)) != len(inputs):
        raise ValueError("name one to eight distinct Boolean inputs in parameter order")
    rows = promise["allow_when"]
    if not isinstance(rows, list) or len(rows) > 32 or not all(
        row and conditions(row, inputs) for row in rows
    ):
        raise ValueError("allow_when accepts up to 32 rows of named Boolean input values")
    if version_two:
        examples = promise["examples"]
        if not isinstance(examples, list) or len(examples) > 32 or not all(
            isinstance(case, dict) and set(case) == {"name", "when", "allow"}
            and isinstance(case["name"], str) and case["name"].strip() and len(case["name"]) <= 200
            and conditions(case["when"], inputs) and type(case["allow"]) is bool for case in examples
        ):
            raise ValueError("examples accepts up to 32 named situations with Boolean conditions and decisions")
    subject = promise["subject"]
    if not isinstance(subject, str) or str(uuid.UUID(subject)) != subject:
        raise ValueError("subject must be a canonical GraphC function UUID")
    path = promise["implementation"]
    if not isinstance(path, str) or not re.fullmatch(r"[a-zA-Z0-9_/-]+\.body\.json", path):
        raise ValueError("implementation must name a repository-relative .body.json file")
    if Path(path).is_absolute() or Path(path).as_posix() != path:
        raise ValueError("implementation must use a canonical repository-relative path")
    return promise


def conditions(row, inputs):
    return isinstance(row, dict) and set(row) <= set(inputs) and all(type(value) is bool for value in row.values())


def matches(row, values):
    return all(values[name] == value for name, value in row.items())


def contradictions(promise):
    """Find a concrete case for each distinct conflict between expected outcomes and the rule."""
    examples = promise.get("examples", [])
    findings = {}
    for combination in product((False, True), repeat=len(promise["inputs"])):
        values = dict(zip(promise["inputs"], combination, strict=True))
        allows = any(matches(row, values) for row in promise["allow_when"])
        relevant = [(index, case) for index, case in enumerate(examples) if matches(case["when"], values)]
        for index, case in relevant:
            if case["allow"] != allows:
                findings.setdefault((index,), {"examples": [case["name"]], "inputs": values,
                                                 "expected": case["allow"], "rule": allows})
            for other, second in relevant:
                if index < other and case["allow"] != second["allow"]:
                    findings.setdefault((index, other), {"examples": [case["name"], second["name"]],
                                                          "inputs": values})
    return [findings[key] for key in sorted(findings, key=lambda key: (-len(key), key))]


def rule(promise):
    inputs = promise["inputs"]
    clauses = []
    for row in promise["allow_when"]:
        literals = [["eq", ["arg", index], row[name]] for index, name in enumerate(inputs) if name in row]
        clauses.append(reduce(lambda a, b: ["and", a, b], literals))
    expected = reduce(lambda a, b: ["or", a, b], clauses, False)
    return {"op": "graph.verify_behavior", "id": promise["subject"],
            "request": {"ensures": ["eq", ["result"], expected]}}


def verify_view(call, promise, view):
    check = rule(promise)
    node = call("query", id=check["id"], fields=["interface", "effects"], **view)
    interface = {"params": ["bool"] * len(promise["inputs"]), "result": "bool"}
    if node.get("interface") != interface or node.get("effects") != []:
        raise ValueError("subject must have the declared Boolean interface and no effects")
    result = call("verify_behavior", id=check["id"], request=check["request"], **view)
    if result.get("external_sites", 0):
        raise ValueError("the promise subject must have no reachable host calls")
    witness = result.get("counterexample")
    if witness and witness.get("canonical") and isinstance(witness.get("args"), list):
        values = dict(zip(promise["inputs"], witness["args"], strict=True))
        witness["inputs"] = values
        witness["expected"] = any(
            all(values[name] == value for name, value in row.items()) for row in promise["allow_when"]
        )
    return {"promise": promise["id"], "promise_digest": digest(promise),
            "subject_revision": node["revision"], **result}


def check_code(promise, root, binary, database=None, snapshot=None):
    conflicts = contradictions(promise)
    if conflicts:
        return {"status": "contradiction", "promise": promise["id"], "contradictions": conflicts}
    if database is not None:
        if not database.is_file():
            raise ValueError(f"no GraphC database at {database}")
        with Client(binary, database, "--no-cache") as session:
            call = session.call
            if snapshot is None:
                snapshot = call("history", branch="main", limit=1)["head"]
            return {"snapshot_revision": snapshot, **verify_view(call, promise, {"snapshot": snapshot})}
    return check_body(promise, binary, read_json(implementation_path(root, promise)))


def implementation_path(root, promise):
    implementation = root / promise["implementation"]
    if inside_repo(root, implementation) != implementation:
        raise ValueError("the implementation path must be a regular file in the checkout")
    return implementation


def check_body(promise, binary, body):
    with tempfile.TemporaryDirectory(prefix="graphc-promise-") as directory:
        with Client(binary, Path(directory) / "check.sqlite", "--no-cache") as session:
            call = session.call
            tx = call("begin")["tx"]
            call("create", tx=tx, id=promise["subject"], kind="function", name="decision",
                 payload={"interface": {"params": ["bool"] * len(promise["inputs"]), "result": "bool"},
                          "effects": [], "body": body})
            return verify_view(call, promise, {"tx": tx})


def fleet_plan(base, promise_path, promise):
    specification = digest(promise)
    revision = digest([base, promise_path, specification])[:24]
    key = f'{promise["id"]}-{revision}'
    verify = shlex.join(["python3", TOOL, "check", promise_path])
    return {"goal": key, "project": "promise-" + digest(base)[:40], "objective": promise["claim"],
            "budget": 1, "diagnostics": 0, "recoveries": 0, "signoff": True,
            "tasks": [{"key": "implement", "size": "small",
                       "prompt": (f"Update only {promise['implementation']} to satisfy {promise_path}. "
                                  f"The reviewed promise digest is {specification}; the starting commit is {base}. "
                                  f"Use the named counterexample from {verify}. The ordered inputs are Boolean; "
                                  "the body is a GraphC expression returning a Boolean. Report the passing proof."),
                       "execution": {"paths": [promise["implementation"]],
                                     "references": [{"path": promise_path}],
                                     "checks": [verify], "executables": ["python3", "graph-mcp"]}}]}


def run_json(args, *, data=None, cwd=None, timeout=120):
    result = subprocess.run(args, cwd=cwd, input=data, text=True, stdout=subprocess.PIPE,
                            timeout=timeout, check=True)
    return json.loads(result.stdout)


def dispatch(path, promise, binary, fleet_checkout):
    relative = path.relative_to(ROOT).as_posix()
    base = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "HEAD"], text=True).strip()
    with tempfile.TemporaryDirectory(prefix="graphc-promise-fleet-") as directory:
        checkout = Path(directory).resolve() / "checkout"
        subprocess.run(["git", "clone", "--quiet", "--shared", "--no-checkout", ROOT, checkout], check=True)
        subprocess.run(["git", "-C", checkout, "checkout", "--quiet", "--detach", base], check=True)
        committed_promise = inside_repo(checkout, relative)
        if not committed_promise.is_file():
            raise ValueError("commit the promise and its checker before dispatching it")
        reviewed = load_promise(committed_promise)
        if reviewed != promise:
            raise ValueError("commit the promise revision before dispatching it")
        return submit_checkout(checkout, base, relative, reviewed, binary, fleet_checkout)


def submit_checkout(checkout, base, relative, reviewed, binary, fleet_checkout):
    proof = check_code(reviewed, checkout, binary)
    if proof["status"] == "proven":
        return {"status": "satisfied", "base": base, "proof": proof}
    if proof["status"] != "disproven":
        raise ValueError(f"the baseline check is {proof['status']}; dispatch requires a counterexample")
    plan = fleet_plan(base, relative, reviewed)
    cli = ["python3.12", "-B", "-m", "fleet.client"]
    seeded = run_json([*cli, "seed", plan["project"], checkout], cwd=fleet_checkout, timeout=650)
    if seeded.get("head") != base:
        raise ValueError("fleet seed receipt has a different starting commit")
    receipt = run_json([*cli, "submit", "--request-id", plan["goal"], "-"], data=canonical(plan),
                       cwd=fleet_checkout, timeout=140)
    if receipt.get("head") != base or receipt.get("goal") != plan["goal"] or not receipt.get("tasks"):
        raise ValueError(f"unexpected fleet submission receipt: {receipt}")
    return {"status": "queued", "base": base, "promise_digest": digest(reviewed),
            "counterexample": proof.get("counterexample"), "fleet": receipt}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--graph-mcp", default=os.environ.get("GRAPH_MCP", "graph-mcp"))
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("check", "policy", "dispatch"):
        command = commands.add_parser(action)
        command.add_argument("promise", type=Path)
        if action == "check":
            command.add_argument("--db", type=Path)
            command.add_argument("--snapshot", type=int)
        if action == "dispatch":
            command.add_argument("--fleet-checkout", type=Path, required=True)
    args = parser.parse_args()
    try:
        path = args.promise.resolve()
        promise = load_promise(path)
        binary = args.graph_mcp
        if "/" in binary:
            binary = str(Path(binary).resolve())
        if args.action == "check":
            if args.snapshot is not None and (args.db is None or args.snapshot < 1):
                raise ValueError("--snapshot needs a positive revision and --db")
            result = check_code(promise, ROOT, binary, args.db, args.snapshot)
            print(json.dumps(result, indent=2))
            return 0 if result["status"] == "proven" else 1
        if args.action == "policy":
            if contradictions(promise):
                raise ValueError("resolve the conflicts between examples and rules before making a policy")
            result = {"format": "graphc.policy/2", "require": [], "analyses": [rule(promise)]}
        else:
            result = dispatch(inside_repo(ROOT, path), promise, binary, args.fleet_checkout.resolve())
        print(json.dumps(result, indent=2))
        return 0
    except (ValueError, OSError, AssertionError, StopIteration, subprocess.SubprocessError) as error:
        print(f"promise: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
