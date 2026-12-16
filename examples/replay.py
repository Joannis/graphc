#!/usr/bin/env python3
"""Regenerate a contract closure without cached queries and check it using an external solver."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from uuid import UUID


def solve_z3(text):
    run = subprocess.run(["z3", "-in", "-smt2", "-T:10"], text=True, input=text,
                         capture_output=True, timeout=15, check=True)
    return run.stdout.strip()


def solve_cvc5(text):
    import cvc5
    solver = cvc5.Solver(cvc5.TermManager())
    solver.setOption("tlimit-per", "10000")
    parser = cvc5.InputParser(solver)
    parser.setStringInput(cvc5.InputLanguage.SMT_LIB_2_6, text, "graphc")
    result = []
    while True:
        command = parser.nextCommand()
        if command.isNull():
            break
        if command.getCommandName() not in ("set-logic", "declare-fun", "define-fun", "assert", "check-sat"):
            raise ValueError("unexpected solver command")
        answer = command.invoke(solver, parser.getSymbolManager()).strip()
        if answer:
            result.append(answer)
    return " ".join(result)


def check(directory, solve):
    lines = (directory / "manifest.jsonl").read_text().splitlines()
    header, *items = map(json.loads, lines)
    if (header["kind"] != "graphc-smt" or header["format"] != 1 or
            len(items) != header["contracts"] or not items):
        raise ValueError("expected a complete SMT manifest")
    proven = set()
    for item in items:
        subject = item["contract"]
        if str(UUID(subject)) != subject:
            raise ValueError("invalid contract UUID")
        if subject in proven or not set(item["assumptions"]) <= proven:
            raise ValueError("repeated contract or missing assumption")
        for key, expected in (("domain", "sat"), ("violation", "unsat")):
            filename = item[key]["file"]
            if filename != f"{subject}.{key}.smt2" or Path(filename).name != filename:
                raise ValueError("invalid script name")
            answer = solve((directory / filename).read_text(encoding="ascii"))
            if answer != expected:
                return dict(ok=False, contract=subject, part=key, required=expected, observed=answer)
        proven.add(subject)
    return dict(ok=True, snapshot=header["snapshot"], contracts=len(items), checks=2*len(items))


def replay(cli, database, solver, selection=()):
    # Accept only a fresh translation made by the local compiler in our
    # temporary directory. No evidence is supplied to GraphC by this script.
    with tempfile.TemporaryDirectory() as work:
        bundle = Path(work) / "scripts"
        run = subprocess.run([cli, "smt", database, bundle, "--no-cache", *selection],
                             text=True, stdout=subprocess.PIPE, timeout=120, check=True)
        result = check(bundle, solve_cvc5 if solver == "cvc5" else solve_z3)
        return dict(result, solver=solver, manifest=json.loads(run.stdout)["manifest"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--db", required=True, type=Path)
    parser.add_argument("--root", help="one contract or proof UUID and its assumptions")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--snapshot", type=int)
    source.add_argument("--branch")
    parser.add_argument("--solver", choices=("z3", "cvc5"), default="z3")
    args = parser.parse_args()
    if not args.db.is_file():
        parser.error("--db must be an existing GraphC store")
    selection = []
    for field in ("root", "branch", "snapshot"):
        value = getattr(args, field)
        if value is not None:
            selection.extend(["--" + field, str(value)])
    if args.solver == "cvc5":
        try:
            import cvc5
        except ImportError:
            parser.error("install the optional cvc5 Python package for this solver")
    try:
        result = replay(args.bin / "graphc", args.db, args.solver, selection)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(json.dumps({"ok": False, "error": str(error)}), file=sys.stderr)
        return 1
    print(json.dumps(result))
    return 0 if result["ok"] else 2


if __name__ == "__main__":
    sys.exit(main())
