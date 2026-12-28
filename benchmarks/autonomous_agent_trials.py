#!/usr/bin/env python3
"""Run matched, randomized, local GraphC/Rust developer trials and emit JSONL.

Rust requires --rust-image naming a previously installed Docker image with
rustc and standard POSIX tools. The harness never pulls an image or model.
"""

import argparse
import base64
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import secrets
import select
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "examples"))
from agent import Client
from base64_filter import MAIN, SOLVER, changes as base64_changes

TELEMETRY = "c1cfe847-2053-40c1-b36b-1e4a44949036"
ENTRY = "c1cfe847-2053-40c1-b36b-1e4a44949037"
GRAMMAR = """GraphC bodies are prefix JSON expressions. Integers are i64; use [\"input_length\"],
[\"byte\", index], [\"emit\", byte], [\"if\", predicate, x, y], [\"add\", a,b], [\"sub\", a,b],
[\"mul\", a,b], [\"div\", a,b], [\"rem\", a,b], [\"eq\", a,b], [\"lt\", a,b], [\"le\", a,b],
[\"bit_and\", a,b], [\"bit_or\", a,b], [\"shl\", a,b], [\"lshr\", a,b], [\"let\", value, expr],
[\"local\", de_bruijn_index], [\"array\", ...] (operands execute in order), [\"length\", array],
[\"fold\", static_max_count, runtime_count, initial_value, step] (step locals 0=accumulator, 1=index).
Emit returns its byte. Return the number of bytes emitted. No external operations allowed."""
TEXT = {
    "base64": "Encode the byte buffer in standard RFC 4648 Base64 with +, / and = padding. No newline.",
    "telemetry": "Emit four bytes counting occurrences of ASCII 0, 1, 2 and 3, in that order. Ignore every other byte.",
}
RUST_REUSE = {
    "base64": """pub fn candidate(input:&[u8])->Vec<u8>{
        let alphabet=b\"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/\";
        let mut out=Vec::new(); for c in input.chunks(3) {
        let x=(c[0] as usize)<<16 | (c.get(1).copied().unwrap_or(0) as usize)<<8
          | c.get(2).copied().unwrap_or(0) as usize;
        out.push(alphabet[x>>18]);out.push(alphabet[(x>>12)&63]);
        out.push(if c.len()>1 {alphabet[(x>>6)&63]} else {b'='});
        out.push(if c.len()>2 {alphabet[x&63]} else {b'='}); } out }""",
    "telemetry": """pub fn candidate(input:&[u8])->Vec<u8>{
        let mut out=vec![0u8;4]; for &b in input {if (b'0'..=b'3').contains(&b) {
        out[(b-b'0') as usize]+=1; }} out }""",
}
RUST_DRIVER = """
use std::io::{self, Read, Write};
mod submission;
fn main(){
 let mut input=Vec::new(); io::stdin().read_to_end(&mut input).unwrap();
 let mut start=0; let stdout=io::stdout(); let mut out=stdout.lock();
 while start < input.len(){
   let n=u16::from_be_bytes([input[start],input[start+1]]) as usize; start+=2;
   let row=submission::candidate(&input[start..start+n]); start+=n;
   assert!(row.len()<=1024);
   out.write_all(&(row.len() as u16).to_be_bytes()).unwrap(); out.write_all(&row).unwrap();
 }
}
"""
GRAPH_TOOLS = "graph.begin,graph.batch,graph.abort,graph.commit,graph.execute,graph.workflow,graph.preview,graph.stage_review,graph.create,graph.add_test"


def compact(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=True)


def emit(row):
    print(compact(row), flush=True)


def oracle(workload, data):
    if workload == "base64":
        return base64.b64encode(data)
    return bytes(data.count(bytes([key])) for key in b"0123")


def bytes_value(data):
    return {"hex": data.hex()}


def example(workload, data):
    answer = oracle(workload, data)
    return {"args": [], "input": bytes_value(data), "expected": len(answer),
            "expected_output": bytes_value(answer)}


def public_cases():
    return [b"", b"f", b"fo", b"foo", b"00123x", b"\x00\xff\xfb"]


def hidden_cases(seed):
    rng = random.Random(seed)
    return [b"0" * 255, b"0123" * 63, b"\xfb\xff\xff", *[
        rng.randbytes(n) for n in (1, 2, 3, 5, 15, 16, 17, 127, 254, 255)]]


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        raise ValueError("local Ollama redirects are forbidden")


class Ollama:
    def __init__(self, port, model, context, predict, temperature):
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())
        self.url = f"http://127.0.0.1:{port}"
        self.model = model
        self.context, self.predict, self.temperature = context, predict, temperature
        models = self.request("/api/tags", timeout=8)["models"]
        self.digest = next((row["digest"] for row in models if row["name"] == model), None)
        if not self.digest:
            raise ValueError("requested Ollama weights are not installed locally")
        self.version = self.request("/api/version", timeout=8)["version"]

    def request(self, path, value=None, timeout=30):
        body = compact(value).encode() if value is not None else None
        request = urllib.request.Request(self.url + path, body,
                                         {"Content-Type": "application/json"})
        with self.opener.open(request, timeout=timeout) as response:
            data = response.read(1024 * 1024 + 1)
        if len(data) > 1024 * 1024:
            raise ValueError("local backend response exceeded 1 MiB")
        return json.loads(data)

    def generate(self, prompt, seed, timeout, role, usage, field, specification):
        request = {"model": self.model, "prompt": prompt, "think": False, "stream": False,
                   "format": {"type": "object", "required": [field],
                              "additionalProperties": False, "properties": {field: specification}},
                   "keep_alive": "5m", "options": {
                       "seed": seed, "num_ctx": self.context, "num_predict": self.predict,
                       "temperature": self.temperature, "top_p": 0.9}}
        start = time.monotonic()
        report = self.request("/api/generate", request, timeout)
        result = report["response"]
        usage.append({"role": role, "wall_seconds": time.monotonic() - start,
                      "backend_prompt_eval_count": report.get("prompt_eval_count"),
                      "backend_eval_count": report.get("eval_count"),
                      "backend_cached_input_tokens": report.get("cache_read_input_tokens"),
                      "prompt_bytes": len(prompt.encode()), "output_bytes": len(result.encode()),
                      "done_reason": report.get("done_reason"),
                      "output_sha256": hashlib.sha256(result.encode()).hexdigest()})
        return json.loads(result)


def assignment(language, track, workload, retry):
    want = TEXT[workload]
    examples = [(data.hex(), oracle(workload, data).hex()) for data in public_cases()]
    intro = f"Implement a byte-buffer function, input size 0..255. {want} Examples input/output hex: {compact(examples)}. "
    if track == "reuse":
        language_hint = "GraphC approved function" if language == "graphc" else "Rust approved function"
        task = f"The only approved {language_hint} names are base64 and telemetry. Select the compatible one. Return JSON exactly {{\"reuse\":\"NAME\"}}."
    elif language == "graphc":
        task = GRAMMAR + ' Return JSON exactly {"body": EXPRESSION}.'
    else:
        task = 'Return JSON exactly {"source":"pub fn candidate(input: &[u8]) -> Vec<u8> { ... }"}. Use safe Rust, standard library only, no ambient IO and no crates.'
    return intro + task + (f" Previous attempt outcome: {retry}." if retry else "")


def telemetry_fixture():
    def count(k):
        return ["fold", 255, ["input_length"], 0, ["add", ["local", 0],
                ["if", ["eq", ["byte", ["local", 1]], k], 1, 0]]]
    return [{"op": "graph.create", "args": {"id": TELEMETRY, "kind": "function",
            "name": "telemetry", "payload": {
                "interface": {"params": [], "result": "i64"}, "effects": ["input", "output"],
                "body": ["length", ["array", *[["emit", count(k)] for k in b"0123"]]]}}}]


def wrapper(subject):
    return {"op": "graph.create", "args": {"id": ENTRY, "kind": "function", "payload": {
        "interface": {"params": [], "result": "i64"}, "effects": ["input", "output"],
        "body": ["call", subject]}}}


def integration_changes(workload, subject):
    return [{"op": "graph.add_test", "args": dict(example(workload, data), subject=subject,
                                                   suite="integration")}
            for data in public_cases()]


class DeadlineClient(Client):
    def __init__(self, deadline, *args):
        self.deadline = deadline
        self.incoming = bytearray()
        try:
            super().__init__(*args)
        except (OSError, ValueError, TimeoutError, EOFError, AssertionError, KeyError):
            if hasattr(self, "process"):
                self.process.kill()
                self.process.wait(timeout=2)
            raise

    def rpc(self, method, params):
        self.sequence += 1
        self.send({"jsonrpc": "2.0", "id": self.sequence, "method": method, "params": params})
        descriptor = self.process.stdout.fileno()
        while b"\n" not in self.incoming:
            remaining = self.deadline - time.monotonic()
            if remaining <= 0 or not select.select([descriptor], [], [], remaining)[0]:
                raise TimeoutError("assignment_deadline")
            chunk = os.read(descriptor, 65536)
            if not chunk:
                raise EOFError("graph_mcp_disconnected")
            self.incoming.extend(chunk)
            if len(self.incoming) > 2 * 1024 * 1024:
                raise ValueError("graph_mcp_response_limit")
        line, _, self.incoming = self.incoming.partition(b"\n")
        self.response_bytes += len(line) + 1
        reply = json.loads(line)
        if reply.get("id") != self.sequence or "error" in reply:
            raise ValueError("graph_mcp_protocol_error")
        return reply["result"]

    def __exit__(self, *exc):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=max(0.1, min(2, self.deadline - time.monotonic())))
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait(timeout=2)


def graph_check(config, track, workload, submission, root, deadline, seed, ledger):
    binary = config.bin / "graph-mcp"
    with DeadlineClient(deadline, binary, root / "graph.sqlite", "--structured-only", "--allow-spec-changes",
                "--policy", "release", "--tools", GRAPH_TOOLS, *SOLVER, "-O2") as client:
        tool_list = client.rpc("tools/list", {})
        usage = {"definitions_utf8_bytes": len(compact(tool_list).encode()), "calls": 0}
        ledger.append(usage)

        def call(name, **args):
            remaining = int(1000 * (deadline - time.monotonic()))
            if remaining <= 0 or usage["calls"] >= config.tool_calls:
                raise TimeoutError("assignment time or tool budget exhausted")
            usage["calls"] += 1
            reply = client.rpc("tools/call", {"name": "graph." + name, "arguments": args,
                "_meta": {"graphc/timeoutMs": min(60000, remaining)}})
            result = reply["structuredContent"]
            usage["request_utf8_bytes"] = client.request_bytes
            usage["response_utf8_bytes"] = client.response_bytes
            if reply["isError"]:
                diagnostic = next(iter(result.get("diagnostics", [])), {})
                obstruction = diagnostic.get("message") or result.get("message")
                if obstruction is None:
                    failure = next(iter(result.get("results", [])), {})
                    obstruction = failure.get("status")
                raise ValueError(": ".join(str(part) for part in
                                         (name, result.get("error") or "verification_rejected", obstruction)
                                         if part))
            return result

        if track == "reuse":
            if submission != {"reuse": workload}:
                raise ValueError("incompatible_capability")
            tx = call("begin")["tx"]
            subject = MAIN if workload == "base64" else TELEMETRY
            fixture = list(base64_changes()) if workload == "base64" else (
                telemetry_fixture() + [wrapper(subject), *integration_changes(workload, ENTRY)])
            call("batch", tx=tx, changes=fixture)
            commit = call("commit", tx=tx)
            phase = call("begin")
            plan = call("workflow", intent="implement", id=subject, tx=phase["tx"],
                        revision=phase["snapshot"], request={"interface": {"params": [], "result": "i64"},
                        "effects": ["input", "output"]}, examples=[example(workload, b"foo")])
            if plan.get("status") not in {"reused", "preview"}:
                raise ValueError("capability_plan_rejected")
            if plan.get("status") == "preview":
                call("stage_review", review=plan["preview"]["review"], tx=phase["tx"])
                commit = call("commit", tx=phase["tx"])
            else:
                call("abort", tx=phase["tx"])
        else:
            if set(submission) != {"body"}:
                raise ValueError("expected_graph_body")
            subject = TELEMETRY
            payload = {"interface": {"params": [], "result": "i64"},
                       "effects": ["input", "output"], "body": submission["body"]}
            tx = call("begin")["tx"]
            call("batch", tx=tx, changes=[{"op": "graph.create", "args": {
                "id": subject, "kind": "function", "payload": payload}}, wrapper(subject),
                *integration_changes(workload, ENTRY)])
            commit = call("commit", tx=tx)
        execute = MAIN if track == "reuse" and workload == "base64" else ENTRY
        for data in hidden_cases(seed):
            expected = oracle(workload, data)
            try:
                got = call("execute", id=execute, snapshot=commit["committed"], args=[], input=bytes_value(data))
            except ValueError as error:
                raise ValueError("hidden_acceptance_failed") from error
            if got.get("result") != len(expected) or got.get("output", {}).get("bytes") != len(expected):
                raise ValueError("hidden_acceptance_failed")
            output = got["output"].get("data", "")
            captured = bytes.fromhex(output["hex"]) if isinstance(output, dict) else output.encode()
            if captured != expected:
                raise ValueError("hidden_acceptance_failed")
        return {"snapshot": commit["snapshot"], "release_stats": commit["stats"],
                "hidden_cases_passed": len(hidden_cases(seed))}


def rust_check(config, track, workload, submission, root, deadline, seed, ledger):
    if track == "reuse":
        if submission != {"reuse": workload}:
            raise ValueError("incompatible_capability")
        source = RUST_REUSE[workload]
    else:
        if set(submission) != {"source"} or not isinstance(submission["source"], str):
            raise ValueError("expected_rust_source")
        source = submission["source"]
    if len(source.encode()) > 16384:
        raise ValueError("source_limit")
    (root / "submission.rs").write_text(source)
    (root / "main.rs").write_text(RUST_DRIVER)
    root.chmod(0o755)
    cases = public_cases() + hidden_cases(seed)
    inputs = b"".join(struct.pack(">H", len(row)) + row for row in cases)
    expected = b"".join(struct.pack(">H", len(out)) + out for out in
                        (oracle(workload, row) for row in cases))
    name = "graphc-trial-" + secrets.token_hex(8)
    command = ["docker", "run", "--rm", "--pull=never", "--name", name, "--network", "none",
        "--read-only", "--cap-drop=ALL", "--security-opt=no-new-privileges", "--pids-limit=32",
        "--memory=512m", "--cpus=1", "--user=65534:65534", "--tmpfs", "/tmp:rw,noexec,size=16m",
        "--tmpfs", "/work:rw,exec,size=64m,mode=1777", "--mount",
        f"type=bind,src={root},dst=/source,readonly", "--entrypoint", "/bin/sh", "-i",
        config.rust_image, "-ec", "cd /work; rustc --edition 2021 -O /source/main.rs -o candidate"
        " 2>compile.err || { head -c 2048 compile.err >&2; exit 2; };"
        " ./candidate > out 2>run.err || { head -c 2048 run.err >&2; exit 3; };"
        " head -c 65536 out"]
    usage = {"calls": 1, "request_utf8_bytes": len(compact(command).encode()) + len(inputs)}
    ledger.append(usage)
    try:
        run = subprocess.run(command, input=inputs, capture_output=True,
                             timeout=max(0.1, deadline - time.monotonic()), check=False)
    finally:
        subprocess.run(["docker", "rm", "-f", name], capture_output=True, timeout=5, check=False)
    usage["response_utf8_bytes"] = len(run.stdout) + len(run.stderr)
    if run.returncode != 0:
        usage["exit_code"] = run.returncode
        if run.returncode == 2:
            usage["compiler_diagnostic"] = run.stderr.decode(errors="replace").splitlines()[:2]
            raise ValueError("isolated_rust_build_rejected")
        if run.returncode == 3:
            raise ValueError("isolated_rust_runtime_rejected")
        raise ValueError("isolated_rust_environment_rejected")
    if run.stdout != expected:
        raise ValueError("hidden_acceptance_failed")
    return {"hidden_cases_passed": len(hidden_cases(seed))}


def trial(config, backend, key):
    language, workload, track, agents, repetition = key
    seed = int.from_bytes(hashlib.sha256(compact([config.seed, workload, agents, repetition]).encode()).digest()[:4], "big") >> 1
    result = {"kind": "trial", "language": language, "workload": workload, "track": track,
              "agents": agents, "repetition": repetition, "seed": seed,
              "human_interventions": 0, "orchestration_model_tokens": 0, "cost_basis": "local_unpriced"}
    if language == "rust" and not config.rust_image:
        return dict(result, status="blocked", reason="no_local_network_disabled_rust_image")
    start = time.monotonic()
    deadline = start + config.seconds
    workers = []

    def author(index):
        worker = {"author": index, "model_usage": [], "tool_usage": [], "attempts": []}
        retry = None
        for attempt in range(config.attempts):
            try:
                with tempfile.TemporaryDirectory(prefix="graphc-developer-trial-") as temp:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise TimeoutError("assignment_deadline")
                    if track == "reuse":
                        field, specification = "reuse", {"enum": list(TEXT)}
                    elif language == "graphc":
                        field, specification = "body", {}
                    else:
                        field, specification = "source", {"type": "string"}
                    submission = backend.generate(assignment(language, track, workload, retry),
                        (seed + index * 64 + attempt) % 2147483647, remaining, "developer", worker["model_usage"],
                        field, specification)
                    candidate = compact(submission)
                    if len(candidate.encode()) > 16384 or not isinstance(submission, dict):
                        raise ValueError("submission_shape")
                    verify = graph_check if language == "graphc" else rust_check
                    checked = verify(config, track, workload, submission, Path(temp), deadline, seed, worker["tool_usage"])
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise TimeoutError("assignment_deadline")
                    prompt = ("Independently review this assignment and candidate. Mechanical held-out "
                              "checks passed. Evaluate specification adequacy. Return exactly JSON "
                              "{\"decision\":\"accept\"} or {\"decision\":\"reject\"}.\n" +
                              TEXT[workload] + "\n" + candidate)
                    decision = backend.generate(prompt, (seed + index * 64 + 32 + attempt) % 2147483647,
                                                remaining, "reviewer", worker["model_usage"],
                                                "decision", {"enum": ["accept", "reject"]})
                    checked["review"] = decision
                    if decision != {"decision": "accept"}:
                        raise ValueError("review_rejected")
                    worker["accepted_seconds"] = time.monotonic() - start
                    worker["evidence"] = checked
                    worker["attempts"].append("accepted")
                    return worker
            except (ValueError, AssertionError, TimeoutError, EOFError, KeyError,
                    OSError, subprocess.SubprocessError) as error:
                retry = str(error).splitlines()[0][:160] or type(error).__name__
                worker["attempts"].append(retry)
                if time.monotonic() >= deadline:
                    break
        return worker

    with ThreadPoolExecutor(max_workers=agents) as pool:
        for worker in as_completed([pool.submit(author, i) for i in range(agents)]):
            workers.append(worker.result())
    accepted = [row["accepted_seconds"] for row in workers if "accepted_seconds" in row]
    usage = [call for worker in workers for call in worker["model_usage"]]
    totals = {}
    for role in ("developer", "reviewer"):
        calls = [call for call in usage if call["role"] == role]
        totals[role] = {"calls": len(calls)}
        for field in ("backend_prompt_eval_count", "backend_eval_count", "backend_cached_input_tokens"):
            observations = [call[field] for call in calls]
            totals[role][field] = sum(observations) if None not in observations else None
    return dict(result, status="accepted" if accepted else "failed", wall_seconds=time.monotonic() - start,
                accepted_seconds=min(accepted) if accepted else None, model_totals=totals,
                retries=sum(max(0, len(row["attempts"]) - 1) for row in workers),
                workers=sorted(workers, key=lambda row: row["author"]))


def pin_binaries(source, destination):
    digests = {}
    for name in ("graph-mcp", "graph-runner"):
        original = source / name
        before = original.stat()
        copied = destination / name
        shutil.copy2(original, copied)
        after = original.stat()
        if (before.st_ino, before.st_size, before.st_mtime_ns) != (after.st_ino, after.st_size, after.st_mtime_ns):
            raise ValueError(f"binary changed while pinning {name}")
        digests[name] = hashlib.sha256(copied.read_bytes()).hexdigest()
    return digests


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=ROOT / "build/dev")
    parser.add_argument("--model", default="qwen3:4b-instruct")
    parser.add_argument("--port", type=int, default=11434)
    parser.add_argument("--rust-image", help="existing local Rust image, never pulled")
    parser.add_argument("--agents", type=int, nargs="+", default=[1, 2, 4, 8], choices=[1, 2, 4, 8])
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--attempts", type=int, default=2)
    parser.add_argument("--seconds", type=int, default=90)
    parser.add_argument("--context", type=int, default=4096)
    parser.add_argument("--output-tokens", type=int, default=512)
    parser.add_argument("--temperature", type=float, default=0.2)
    parser.add_argument("--seed", type=int, default=12877)
    parser.add_argument("--tool-calls", type=int, default=32)
    config = parser.parse_args()
    config.bin = config.bin.resolve()
    if not (1 <= config.repetitions <= 30 and 1 <= config.attempts <= 5 and
            10 <= config.seconds <= 300 and 1024 <= config.context <= 16384 and
            32 <= config.output_tokens <= config.context // 2 and 1 <= config.tool_calls <= 64):
        parser.error("invalid trial budget")
    if config.rust_image:
        inspect = subprocess.run(["docker", "image", "inspect", "--format", "{{.Id}}", config.rust_image],
                                 capture_output=True, text=True, timeout=10, check=False)
        if inspect.returncode != 0:
            parser.error("--rust-image must name an already installed local image")
        config.rust_image = inspect.stdout.strip()
    cases = [(language, workload, track, n, rep) for language in ("graphc", "rust")
             for workload in TEXT for track in ("reuse", "scratch")
             for n in sorted(set(config.agents)) for rep in range(config.repetitions)]
    random.Random(config.seed).shuffle(cases)
    settings = vars(config).copy()
    settings["bin"] = str(settings["bin"])
    try:
        backend = Ollama(config.port, config.model, config.context, config.output_tokens, config.temperature)
    except (OSError, ValueError, KeyError) as error:
        emit({"kind": "environment", "backend": "unavailable", "reason": str(error),
              "settings": settings, "scheduled_trials": len(cases)})
        for language, workload, track, agents, repetition in cases:
            emit({"kind": "trial", "language": language, "workload": workload, "track": track,
                  "agents": agents, "repetition": repetition, "status": "blocked",
                  "reason": "local_model_backend_unavailable"})
        emit({"kind": "summary", "trial_count": len(cases), "accepted": 0,
              "failed": 0, "blocked": len(cases)})
        return
    with tempfile.TemporaryDirectory(prefix="graphc-pinned-development-toolchain-") as pinned:
        path = Path(pinned)
        binaries = pin_binaries(config.bin, path)
        config.bin = path
        emit({"kind": "environment", "model_digest": backend.digest, "backend": f"ollama {backend.version}",
              "system": platform.platform(), "logical_cpus": os.cpu_count(), "settings": settings,
              "graphc_binary_sha256": binaries,
              "scheduled_trials": len(cases), "budget_scope": "context and output per model call; tool calls per attempt",
              "collaboration": "independent_parallel_authors", "integration_driver": "fixed deterministic validator; isolated model reviewer",
              "token_accounting": "backend counters and wire UTF-8 bytes",
              "pricing": "unpriced local compute", "proxy": False})
        count = Counter({"accepted": 0, "failed": 0, "blocked": 0})
        groups = defaultdict(list)
        for key in cases:
            row = trial(config, backend, key)
            count[row["status"]] += 1
            groups[key[:-1]].append(row)
            emit(row)
        for (language, workload, track, n), rows in sorted(groups.items()):
            durations = sorted(row["accepted_seconds"] for row in rows if row["status"] == "accepted")
            emit({"kind": "group", "language": language, "workload": workload, "track": track,
                  "agents": n, "trial_count": len(rows), "status_counts": Counter(row["status"] for row in rows),
                  "accepted_latency_samples": len(durations),
                  "accepted_latency_median_s": statistics.median(durations) if durations else None,
                  "accepted_latency_max_s": max(durations) if durations else None})
        emit({"kind": "summary", "trial_count": len(cases), **count})

if __name__ == "__main__":
    main()
