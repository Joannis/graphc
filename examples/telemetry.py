#!/usr/bin/env python3
"""Build a four-channel measurement summarizer through GraphC's public MCP API."""
import argparse
import json
from pathlib import Path
import tempfile

from agent import Client, contract


def uid(n):
    return f"53000000-0000-4000-8000-{n:012d}"


DIGIT, PARSE, ADD, FINISH, STEP, SUMMARY, MAIN = range(1, 8)
I, B = "i64", "bool"
MODE = {"enum": ["empty", "channel", "separator", "sign", "value", "bad"]}
ROW = {"record": {"mode": MODE, "channel": I, "digits": I, "negative": B,
                  "magnitude": I, "cr": B}}
STATS = {"record": dict.fromkeys(["alerts", "count", "min", "max", "sum"], I)}
STATE = {"record": {"row": ROW, "blank": I, "invalid": I, "valid": I,
                    "channels": {"array": STATS, "length": 4}}}
CHANNEL = {"record": {**STATS["record"], "mean": I}}
EMPTY = {"enum": ["empty"]}
OUTPUT = {"ok": CHANNEL, "error": EMPTY}
REPORT = {"record": {"valid": I, "blank": I, "invalid": I, "threshold": I,
                     "channels": {"array": OUTPUT, "length": 4}}}
BLANK = dict(mode="empty", channel=0, digits=0, negative=False, magnitude=0, cr=False)
ZERO = dict.fromkeys(STATS["record"], 0)
INITIAL = dict(row=BLANK, blank=0, invalid=0, valid=0, channels=[ZERO] * 4)
A, B1, C = ["arg", 0], ["arg", 1], ["arg", 2]
LOCAL, INDEX, RESULT = ["local", 0], ["local", 1], ["result"]


def field(record, key):
    return ["field", record, key]


def update(record, **fields):
    for name, value in fields.items():
        record = ["with", record, name, value]
    return record


def choose(test, yes, no):
    return ["if", test, yes, no]


def invoke(fn, *args):
    return ["call", uid(fn), *args]


def mode(name):
    return ["literal", MODE, name]


def parse():
    """Recognize one row byte. Only STEP consumes LF."""
    row, char = A, B1

    def phase(name):
        return ["eq", field(row, "mode"), mode(name)]

    invalid = update(row, mode=mode("bad"))
    first = choose(["and", ["ge", char, 48], ["le", char, 51]],
                   update(row, mode=mode("channel"), channel=["sub", char, 48]), invalid)
    comma = choose(["eq", char, 44], update(row, mode=mode("separator")), invalid)
    sign = update(row, negative=True, mode=mode("sign"))
    next_digit = update(row, mode=mode("value"), digits=["add", field(row, "digits"), 1],
                        magnitude=["add", ["mul", field(row, "magnitude"), 10],
                                   ["sub", char, 48]])
    digit = choose(["and", invoke(DIGIT, char), ["lt", field(row, "digits"), 6]],
                   next_digit, invalid)
    number = choose(["and", phase("separator"), ["eq", char, 45]], sign, digit)
    body = choose(phase("empty"), first, choose(phase("channel"), comma, number))
    return choose(["or", phase("bad"), field(row, "cr")], invalid,
                  choose(["eq", char, 13], update(row, cr=True), body))


def add():
    """Accumulate one valid reading. The alert threshold is inclusive."""
    stats, value, threshold = A, B1, C
    first = ["eq", field(stats, "count"), 0]
    return ["record", {
        "alerts": ["add", field(stats, "alerts"), choose(["ge", value, threshold], 1, 0)],
        "count": ["add", field(stats, "count"), 1],
        "sum": ["add", field(stats, "sum"), value],
        "min": choose(["or", first, ["lt", value, field(stats, "min")]], value, field(stats, "min")),
        "max": choose(["or", first, ["gt", value, field(stats, "max")]], value, field(stats, "max")),
    }]


def finish():
    """Commit a complete row or count a rejected one, then reset the parser."""
    state, threshold, newline = A, B1, C
    row, channels = field(state, "row"), field(state, "channels")
    number, channel = field(row, "magnitude"), field(row, "channel")
    value = choose(field(row, "negative"), ["sub", 0, number], number)
    fresh = update(state, row=["literal", ROW, BLANK])
    stats = invoke(ADD, ["at", channels, channel], value, threshold)
    ok = update(fresh, channels=["put", channels, channel, stats],
                valid=["add", field(state, "valid"), 1])
    invalid = update(fresh, invalid=["add", field(state, "invalid"), 1])
    blank = update(fresh, blank=["add", field(state, "blank"), 1])
    terminated = ["or", newline, ["not", field(row, "cr")]]
    valid_id = ["and", ["ge", channel, 0], ["lt", channel, 4]]
    valid = ["and", ["eq", field(row, "mode"), mode("value")], valid_id]
    empty = ["eq", field(row, "mode"), mode("empty")]
    return choose(terminated, choose(empty, choose(newline, blank, fresh),
                                     choose(valid, ok, invalid)), invalid)


def summary():
    """Use an explicit empty variant for a channel without valid data."""
    count = field(A, "count")
    defined = {key: field(A, key) for key in STATS["record"]}
    defined["mean"] = ["div", field(A, "sum"), count]
    return choose(["gt", count, 0], ["ok", EMPTY, ["record", defined]],
                  ["error", CHANNEL, ["literal", EMPTY, "empty"]])


def main_body():
    scanned = ["fold", 16777216, ["input_length"], ["literal", STATE, INITIAL],
               invoke(STEP, LOCAL, ["byte", INDEX], A)]

    # Each channel reports independently. Handle empty channels here so
    # one missing stream never hides the other three measurements.
    def channel(index):
        reading = invoke(SUMMARY, ["at", field(LOCAL, "channels"), index])
        return ["match", reading, "summary", {
            "ok": ["ok", EMPTY, ["ref", "summary"]],
            "error": ["error", CHANNEL, ["ref", "summary"]],
        }]

    channels = [channel(i) for i in range(4)]
    return ["let", invoke(FINISH, scanned, A, False),
            ["record", {"valid": field(LOCAL, "valid"), "blank": field(LOCAL, "blank"),
                        "invalid": field(LOCAL, "invalid"), "threshold": A,
                        "channels": ["array", *channels]}]]


SAMPLE = "0,120\n1,-2\r\n2,10\ninvalid\n\n0,-5\n1,10\n2,999999\n2,1234567\n4,2\n0,10"
EXPECTED = {"threshold": 10, "valid": 7, "invalid": 3, "blank": 1, "channels": [
    {"ok": {"alerts": 2, "count": 3, "max": 120, "mean": 41, "min": -5, "sum": 125}},
    {"ok": {"alerts": 1, "count": 2, "max": 10, "mean": 4, "min": -2, "sum": 8}},
    {"ok": {"alerts": 2, "count": 2, "max": 999999, "mean": 500004, "min": 10, "sum": 1000009}},
    {"error": "empty"}]}


def program():
    changes = []

    def node(n, name, kind, payload):
        changes.append({"op": "graph.create", "args": {
            "id": uid(n), "name": name, "kind": kind, "payload": payload}})

    def function(n, name, params, result, body, effects=()):
        node(n, name, "function", {"interface": {"params": params, "result": result},
                                    "effects": list(effects), "body": body})

    def test(n, subject, **spec):
        changes.append({"op": "graph.add_test", "args": {
            "id": uid(n), "subject": uid(subject), **spec}})

    function(DIGIT, "ascii_digit", [I], B, ["and", ["ge", A, 48], ["le", A, 57]])
    function(PARSE, "parse_byte", [ROW, I], ROW, parse())
    function(ADD, "record_reading", [STATS, I, I], STATS, add())
    function(FINISH, "finish_row", [STATE, I, B], STATE, finish())
    function(STEP, "step", [STATE, I, I], STATE,
             choose(["eq", B1, 10], invoke(FINISH, A, C, True),
                    update(A, row=invoke(PARSE, field(A, "row"), B1))))
    function(SUMMARY, "summarize", [STATS], OUTPUT, summary())
    function(MAIN, "main", [I], REPORT, main_body(), ["input"])

    row = dict(BLANK, mode="channel", channel=3)
    test(11, DIGIT, args=[57], expected=True)
    test(12, PARSE, args=[BLANK, 51], expected=row)
    test(13, ADD, args=[ZERO, -42, -42], expected=dict(count=1, min=-42, max=-42, sum=-42, alerts=1))
    test(14, FINISH, args=[INITIAL, 42, True], expected=dict(INITIAL, blank=1))
    test(15, STEP, args=[INITIAL, 51, 42], expected=dict(INITIAL, row=row))
    test(16, SUMMARY, args=[ZERO], expected={"error": "empty"})
    test(17, MAIN, args=[10], input="", expected=dict(valid=0, blank=0, invalid=0, threshold=10,
                                                       channels=[{"error": "empty"}] * 4))
    test(18, MAIN, args=[10], input=SAMPLE, expected=EXPECTED, suite="integration")
    summary_status = ["eq", ["is_ok", RESULT], ["gt", field(A, "count"), 0]]
    test(19, SUMMARY, suite="property", seed=923, cases=256, predicate=summary_status)
    test(20, FINISH, suite="fuzz", seed=143, cases=256)
    node(21, "digit_range", "contract", contract(uid(DIGIT), [
        "eq", RESULT, ["and", ["gt", A, 47], ["lt", A, 58]]]))
    node(22, "summary_status", "contract", contract(uid(SUMMARY), summary_status))
    return changes


def author(binary, database, tokenizer=None, compact=True):
    options = ["--policy", "release", "--jobs", "2", "-O2"]
    if compact:
        options.append("--structured-only")
    with Client(binary, database, *options, tokenizer=tokenizer) as client:
        call = client.call
        tx = call("begin")["tx"]
        call("batch", tx=tx, changes=program())
        checked = call("verify", tx=tx)
        assert checked["ok"] and checked["reproducible_artifacts"] == 7, checked
        compiled = call("compile", tx=tx, id=uid(MAIN))
        assert compiled["total"] == 7, compiled
        run = call("execute", tx=tx, id=uid(MAIN), args=[10], input=SAMPLE)
        assert run["result"] == EXPECTED, run
        committed = call("commit", tx=tx)
        assert committed["stats"]["query_executions"] == 0, committed
        result = {"commit": committed["committed"], "snapshot": committed["snapshot"],
                  "entry": uid(MAIN), "units": compiled["total"], "checks": checked["obligations"],
                  "tests": checked["stats"]["test_executions"], "cases": checked["stats"]["test_cases"],
                  "commit_executions": committed["stats"]["query_executions"],
                  "wire_bytes": {"sent": client.request_bytes, "received": client.response_bytes}}
        if tokenizer:
            result["wire_tokens"] = {"encoding": tokenizer.name, "sent": client.request_tokens,
                                     "received": client.response_tokens}
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/release"))
    parser.add_argument("--db", type=Path, help="keep the graph at a new database path")
    parser.add_argument("--tokens", action="store_true", help="measure MCP wire tokens with tiktoken")
    parser.add_argument("--text-fallback", action="store_true")
    args = parser.parse_args()
    if args.db and args.db.exists():
        parser.error("--db must name a new database")
    tokenizer = None
    if args.tokens:
        import tiktoken
        tokenizer = tiktoken.get_encoding("o200k_base")
    with tempfile.TemporaryDirectory() as work:
        database = args.db or Path(work) / "telemetry.sqlite"
        result = author(args.bin / "graph-mcp", database, tokenizer, not args.text_fallback)
        print(json.dumps(result))


if __name__ == "__main__":
    main()
