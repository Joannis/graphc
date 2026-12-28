"""Replay paired scripted agent turns. Each arm gets a new DB and server."""
import argparse
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from channel import Channel, GRAMMAR, encode

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples"))
from agent import Client

PIN = "85b52d5de4cbd59bb8d1c5017239297374d1ee89"
POLICY = ["--policy", "critical"]
SEED = json.loads((ROOT / "examples/release.json").read_text())
NAMES = {a["name"]: a["id"] for change in SEED["changes"]
         for a in [change["args"]] if a.get("kind") == "function"}
INC, TWICE = NAMES["increment"], NAMES["twice"]
ARG = ["arg", 0]
# Input and accepted final shape are specified separately from the replay.
TASKS = {
    "edit": ("Implement increment by adding 1 on the left. Add test -8 -> -7.",
             INC, ["add", 1, ARG], 5),
    "reuse": ("Implement twice by calling increment twice. Add test 9 -> 11.",
              TWICE, ["call", INC, ["call", INC, ARG]], 5),
    "refactor": ("Refactor increment to subtract -1 with proven equivalence.",
                 INC, ["sub", ARG, -1], 4)
}
TOOLS = "batch,mutate,add_test,begin,query,preview,stage_review,verify,equivalence,refactor,commit"


def check(ok, detail):
    if not ok:
        raise RuntimeError(str(detail)[:1000])


def cli(binary, verb, db, *options, data=None):
    child = subprocess.run([binary / "graphc", verb, db, *options],
                           input=data, capture_output=True, timeout=60, text=True)
    check(child.returncode == 0, (child.stderr, child.stdout))
    return json.loads(child.stdout)


def seed(binary, db, project):
    data = json.loads(encode(SEED))
    if project == "reuse":
        data["changes"][1]["args"]["payload"]["body"] = ["add", ["call", INC, ARG], 1]
    initial = cli(binary, "apply", db, *POLICY, data=encode(data))
    check(initial["ok"], "seed rejected")
    return initial["committed"]


class MCP(Client):
    def __exit__(self, *exc):
        try:
            super().__exit__(*exc)
        finally:
            self.process.stdout.close()

    def call(self, operation, **args):
        reply = self.rpc("tools/call", dict(name="graph." + operation, arguments=args))
        result = reply["structuredContent"]
        check(reply["content"] == [], "expected structured only")
        check(not reply["isError"] or "error" in result or result.get("ok") is False,
              result)
        return result


def backend(binary, db):
    return MCP(binary / "graph-mcp", db, *POLICY, "--structured-only",
               "--tools", ",".join("graph." + op for op in TOOLS.split(",")))


def wire(client):
    return client.request_bytes, client.response_bytes, client.sequence


def replay(client, project, arm, messages):
    def log(role, value):
        messages.append(dict(role=role, content=value if type(value) is str else encode(value)))

    raw = arm == "mcp"
    if raw:
        log("system", client.rpc("tools/list", {})["tools"])
    else:
        log("system", GRAMMAR)
    log("user", TASKS[project][0] + " Inspect first, verify before returning. Functions: "
        + encode(NAMES if raw else list(NAMES)))
    setup = wire(client)
    stats = {"failures": 0}

    def call(op, **args):
        if raw:
            log("assistant", dict(name="graph." + op, arguments=args))
        result = client.call(op, **args)
        if raw:
            log("tool", result)
        if op in ("verify", "equivalence", "refactor") and not result.get("ok"):
            stats["failures"] += 1
        if "stats" in result:
            stats[op] = result["stats"]
        return result

    channel = Channel(call, NAMES)

    def turn(*commands):
        if not raw:
            log("assistant", commands)
        answer = channel.send(encode(commands))
        if not raw:
            log("tool", answer)
        check(answer[-1][0] != "error", answer)
        return answer

    if project == "reuse":
        inc, twice = turn(["q", "increment"], ["q", "twice"])
        turn(["m", twice[0], ["call", inc[0], ["call", inc[0], "x"]]],
             ["t", twice[0], 9, 11], ["v"])
    elif project == "edit":
        h = turn(["q", "increment"])[0][0]
        turn(["m", h, ["add", 1, "x"]], ["t", h, -8, -7], ["v"])
    else:
        h = turn(["q", "increment"])[0][0]
        updated = turn(["r", h, 1], ["q", "increment"])[1]
        turn(["p", updated[0]], ["v"])
    check(channel.ready, "unverified draft")
    return channel, setup, stats


def judge(binary, db, project, base):
    _, node, expected, count = TASKS[project]
    def query(uid):
        return cli(binary, "call", db, "graph.query", "--args", encode(dict(id=uid)))
    subject = query(node)
    body = subject["payload"]["body"]
    extra = None
    if project != "refactor":
        original = {c["args"]["id"] for c in SEED["changes"]}
        added = [o["id"] for o in subject["obligations"]
                 if o["kind"] == "test" and o["id"] not in original]
        check(len(added) == 1, added)
        extra = query(added[0])["payload"]
        x, y = (-8, -7) if project == "edit" else (9, 11)
        check(extra == dict(subject=node, args=[x], expected=y), extra)
    else:
        proof = cli(binary, "call", db, "graph.equivalence", "--no-cache",
                    "--args", encode({"id": node, "from": base}))
        check(proof["ok"] and proof["status"] == "proven", proof)
    check(body == expected, body)
    fresh = cli(binary, "verify", db, *POLICY, "--verbose", "--no-cache")
    statuses = sorted(r["status"] for r in fresh["results"])
    check(fresh["ok"] and statuses == ["passed"] * (count - 2) + ["proven"] * 2, fresh)
    check(fresh["stats"]["test_executions"] >= count - 2, "fresh tests missing")
    return dict(body=body, extra=extra, statuses=statuses, fresh_tests=fresh["stats"]["test_executions"])


def run(binary, project, arm, trace):
    messages = []
    with tempfile.TemporaryDirectory() as work:
        db = Path(work) / "fixture.sqlite"
        base = seed(binary, db, project)
        start = time.perf_counter_ns()
        with backend(binary, db) as client:
            channel, setup, stats = replay(client, project, arm, messages)
            end = time.perf_counter_ns()
            req, resp, trips = wire(client)
            commit = client.call("commit", tx=channel.tx)
            channel.close()
            check(commit["ok"] and commit.get("committed"), commit)
            warm = client.call("verify")
            check(warm["ok"] and warm["stats"]["test_executions"] == 0, warm)
        acceptance = judge(binary, db, project, base)
        total = time.perf_counter_ns() - start
    if trace:
        with trace.open("a") as out:
            print(encode(dict(project=project, arm=arm, messages=messages)), file=out)
    by_role = {role: sum(len(m["content"].encode()) for m in messages if m["role"] == role)
               for role in ("system", "user", "assistant", "tool")}
    print(encode(dict(pin=PIN, project=project, arm=arm, model=None, loops=None,
                      prompt_tokens=None, generated_tokens=None, cached_tokens=None,
                      agent_turns=sum(m["role"] == "assistant" for m in messages),
                      message_bytes=by_role, setup_wire=setup, request_bytes=req,
                      response_bytes=resp, round_trips=trips, agent_ns=end-start, total_ns=total,
                      verification_failures=stats["failures"], accepted=True, judge=acceptance,
                      warm_tests=warm["stats"]["test_executions"],
                      verify_stats=stats["verify"])), flush=True)
    return acceptance


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=ROOT / "build/dev")
    parser.add_argument("--trace", type=Path)
    args = parser.parse_args()
    if args.trace:
        args.trace.touch(exist_ok=False)
    arms = ("mcp", "compact_mcp")
    for i, project in enumerate(TASKS):
        order = arms if i % 2 == 0 else reversed(arms)
        results = [run(args.bin, project, arm, args.trace) for arm in order]
        check(results[0] == results[1], "arms differ")


if __name__ == "__main__":
    main()
