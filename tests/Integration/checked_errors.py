"""Fallible graph interfaces are checked even outside application policy."""
import argparse
from pathlib import Path
import tempfile

from flow import a, create as function
from service import Client
from specializations import stage

outcome = {"ok": "i64", "error": "i64"}
response = {"record": {"status": "i64", "count": "i64"}}
local, outer = ["local", 0], ["local", 1]


def create(*args, **fields):
    fields.setdefault("effects", [])
    return function(*args, **fields)


def observe(x):
    return ["if", ["is_ok", x], ["unwrap", x], ["unwrap_error", x]]


def definitions():
    return [
        create("parse", ["i64"], outcome,
               ["if", ["lt", a, 0], ["error", "i64", a], ["ok", "i64", a]]),
        create("nested", ["i64"], {"ok": outcome, "error": outcome},
               ["if", ["lt", a, 0],
                ["error", outcome, ["error", "i64", a]],
                ["ok", outcome, ["ok", "i64", a]]]),
        create("consume", [outcome], "i64", observe(a)),
        create("untagged", [response], "i64", ["field", a, "count"]),
        create("release", ["i64"], "bool", ["ge", a, 0], failure="false"),
        create("read", ["i64"], response, ["record", {
            "count": a, "status": ["if", ["lt", a, 0], -2, 0]}], failure="status"),
    ]


def cases(call):
    ids = stage(call, definitions())
    parse, release, read = (["call", ids[key], a] for key in ["parse", "release", "read"])
    ok, value = ["is_ok", local], ["unwrap", local]
    code, count = ["field", local, "status"], ["field", local, "count"]
    success = ["eq", code, 0]
    foreign = {"fixture.load": {"params": ["i64"], "result": outcome}}
    condition = ["ge", a, 0]
    loop = ["fold", 12, 3, ["ok", "i64", 0],
            ["if", ok, parse, local]]
    accumulated = ["fold", 12, 3, True, ["if", local, ["is_ok", parse], False]]
    nested = ["call", ids["nested"], a]
    masked = ["if", condition, ["not", release], True]
    nested_check = ["assert", ["is_ok", value], 0]

    def project_after(first, second):
        return ["let", nested, ["if", ok, ["let", ["if", condition, first, second],
                                          ["unwrap", ["unwrap", outer]]], -1]]

    valid = [
        create("checked_join", ["i64"], "i64", project_after(nested_check, nested_check)),
        create("both_layers", ["i64"], "i64",
               ["let", nested, ["if", ok, observe(value), observe(["unwrap_error", local])]]),
        create("propagate", ["i64"], outcome, parse),
        create("handle", ["i64"], "i64", ["call", ids["consume"], parse]),
        create("alias", ["i64"], "i64", ["let", parse, ["let", local,
               ["if", ["not", ["is_ok", outer]], ["unwrap_error", local], value]]]),
        create("guard", ["i64"], "i64", ["let", parse, ["assert", ok, value]]),
        create("checked", ["i64"], "i64", ["let", read, ["if", success, count, code]]),
        create("inverse", ["i64"], "i64", ["let", read,
               ["if", ["ne", 0, code], code, count]]),
        create("aliasCode", ["i64"], "i64", ["let", read, ["let", code,
               ["if", ["eq", local, 0], ["field", outer, "count"], local]]]),
        create("forward", ["i64"], response, read, failure="status"),
        create("on_success", ["i64"], "i64", ["let", read, ["if", success,
            ["call", ids["untagged"], local], code]]),
        create("close", ["i64"], "bool", release, failure="false"),
        create("all_ok", ["i64"], "bool", ["and", release, ["is_ok", parse]], failure="false"),
        create("both", ["i64"], "i64", ["let", read,
               ["if", ["and", success, release], count, -3]]),
        create("loop", ["i64"], "i64", ["let", loop, observe(local)]),
        create("boolLoop", ["i64"], "i64", ["if", accumulated, 1, -3]),
        create("merge", ["i64"], "i64",
               ["let", ["if", condition, parse, parse], observe(local)]),
        create("split", ["i64"], outcome,
               ["let", parse, ["if", condition, local, ["ok", "i64", observe(local)]]]),
    ]
    owned = {"record": {"status": "i64", "data": "bytes"}}
    payload = ["record", {"status": a, "data": ["bytes_literal", ""]}]
    error = ["record", {"status": -2, "data": ["alloc", "bytes", 0]}]
    checked = ["call", "$owner", a]
    fallback = ["if", ["eq", ["field", ["outcome"], "status"], 0],
                ["block", ["do", ["drop", ["outcome"]]], ["return", error]],
                ["move", ["outcome"]]]
    valid += [
        create("owner", ["i64"], owned, payload, effects=["memory"], failure="status"),
        create("dispose", ["i64"], owned, ["block", ["using", "f", 1, False, fallback],
               ["return", checked]], effects=["memory"], failure="status"),
    ]
    accepted = stage(call, valid)
    for name, result in {
        "checked_join": [0, -1], "both_layers": [0, -4], "handle": [0, -4], "alias": [0, -4], "checked": [0, -2],
        "inverse": [0, -2], "aliasCode": [0, -2], "both": [0, -3],
        "loop": [0, -4], "boolLoop": [1, -3], "merge": [0, -4],
        "split": [{"ok": 0}, {"ok": -4}],
        "dispose": [{"data": {"hex": ""}, "status": x} for x in [-2, -4]],
    }.items():
        r = call("execute", id=accepted[name], inputs=[[0], [-4]])
        assert r["results"] == result, (name, r)
    unhandled = [
        project_after(nested_check, 0),
        project_after(0, nested_check),
        # A check inside a branch must not count as a check of the next
        # iteration's projected value, even if it uses the same field.
        ["let", nested, ["if", ok, ["let", ["if", condition, nested_check, 0],
          ["fold", 1, 1, 0, ["let", ["unwrap", ["local", 3]], 0]]], -1]],
        ["let", parse, 0],
        ["let", nested, ["if", ok, ["let", value, 0], -1]],
        ["let", nested, ["if", ok, 0, ["let", ["unwrap_error", local], -1]]],
        ["let", nested, ["if", ok, ["unwrap", value], -1]],
        ["let", parse, ["let", local, 0]],
        ["let", parse, ["if", condition, observe(local), 0]],
        ["let", parse, ["let", ok, 0]],
        ["let", parse, ["if", ok, 0, value]],
        ["let", parse, ["let", ["if", ok, 0, 1], ["unwrap", outer]]],
        ["let", parse, ["if", ["is_ok", parse], value, 0]],
        ["let", parse, ["if", ["or", ok, condition], value, 0]],
        ["let", parse, ["if", ["and", ok, condition], 0, ["unwrap_error", local]]],
        ["let", read, count],
        ["let", read, ["if", success, 0, count]],
        ["let", read, ["if", success, 0, ["call", ids["untagged"], local]]],
        ["let", read, ["if", success, 0, ["field", ["with", local, "status", 0], "count"]]],
        ["let", read, ["if", success, 0, ["if", ["eq", local, local], 1, 0]]],
        ["let", read, code],
        ["let", release, 0],
        ["let", ["if", condition, parse, ["ok", "i64", 7]], 0],
        ["fold", 12, 3, 0, ["let", parse, outer]],
        ["let", parse, ["fold", 12, 0, 0, observe(["local", 2])]],
        ["let", ["fold", 12, 3, parse, parse], observe(local)],
        ["let", loop, 0],
        ["let", accumulated, 0],
    ]
    candidates = [create("bad", ["i64"], "i64", expr) for expr in unhandled]
    candidates += [
        create("ignore", [outcome], "i64", 0),
        create("channel", ["i64"], {"array": outcome, "length": 1}, ["array", parse]),
        create("mask", ["i64"], outcome, ["let", parse, ["ok", "i64", 0]]),
        create("status", ["i64"], response, read),
        create("erase", ["i64"], response, ["let", read, ["if", success, local, local]]),
        create("bool", ["i64"], "bool", release),
        create("invert", ["i64"], "bool", ["not", release], failure="false"),
        create("mask_bool", ["i64"], "bool", ["or", release, True], failure="false"),
        create("mask_branch", ["i64"], "bool", masked, failure="false"),
        create("mask_seed", ["i64"], "bool", ["fold", 1, 0, masked, local], failure="false"),
        create("mask_step", ["i64"], "bool",
               ["fold", 1, 1, True, ["if", local, masked, False]], failure="false"),
        create("raw", ["i64"], "i64", ["let", ["external", "fixture.load", a], 0],
               effects=[], capabilities=foreign),
    ]
    for candidate in candidates:
        error = call("preview", changes=[candidate], error=True)
        assert error["error"] == "unchecked_result", (candidate, error)
        assert error["location"]["field"] == "body", error


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    tools = parser.parse_args().bin
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "checked.sqlite"
        with Client(tools / "graph-mcp", db, "--allow-spec-changes") as agent:
            cases(agent.call)
