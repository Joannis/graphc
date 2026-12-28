#!/usr/bin/env python3
"""Compare direct and compact MCP exchanges for one checked repair."""

import argparse
import json
import sys
import tempfile
from itertools import product
from pathlib import Path

import tiktoken

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests" / "Integration"))
from repair import CORRECT, FLAGS, ROOT, Client, fixture


def prepare(call, tx, revision, expression, workflow, generated):
    site = expression["items"][0]["expression_id"]
    request = {"expression_id": site}
    if not generated:
        request["body"] = CORRECT[1]
    if workflow:
        plan = call("workflow", intent="repair", tx=tx, revision=revision, id=ROOT, request=request)
        assert plan["status"] == "preview", plan
        return plan["review"], plan["candidate"]
    if generated:
        proposal = call("repair", tx=tx, id=ROOT, request=request)
        assert proposal["status"] == "verified", proposal
        changes = proposal["changes"]
    else:
        changes = [{"op": "graph.mutate", "args": {
            "id": ROOT, "if_revision": expression["revision"], "edits": [request]}}]
    plan = call("preview", tx=tx, limit=8, changes=changes)
    return plan["review"], plan["snapshot"]


def trial(binary, encoding, workflow, generated):
    with tempfile.TemporaryDirectory() as work, Client(
        binary, Path(work) / "graph.sqlite", *FLAGS, "--policy", "critical",
        "--no-mutation-testing", tokenizer=encoding,
    ) as client:
        call = client.call
        tx = fixture(call)
        revision = call("diff", tx=tx)["snapshot"]
        expression = call("expressions", tx=tx, id=ROOT, path="/1", depth=0)
        before = client.request_tokens, client.response_tokens
        review, candidate = prepare(call, tx, revision, expression, workflow, generated)
        staged = call("stage_review", tx=tx, review=review)
        assert staged["staged"] and staged["snapshot"] == candidate
        if not workflow and not generated:
            assert call("verify", tx=tx)["ok"]
        requests = client.request_tokens - before[0]
        responses = client.response_tokens - before[1]
        assert call("commit", tx=tx)["ok"]
        assert call("execute", id=ROOT, args=[0])["result"] == 5
        return review, candidate, requests, responses


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/dev"))
    parser.add_argument("--runs", type=int, default=5)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("runs must be positive")
    encoding = tiktoken.get_encoding("o200k_base")
    for run in range(1, args.runs + 1):
        reviews, candidates = {True: set(), False: set()}, set()
        for workflow, generated in product((False, True), (True, False)):
            review, candidate, requests, responses = trial(
                args.bin / "graph-mcp", encoding, workflow, generated)
            reviews[generated].add(review)
            candidates.add(candidate)
            print(json.dumps({
                "run": run, "workflow": workflow, "generated": generated,
                "request_tokens": requests, "response_tokens": responses,
                "total_tokens": requests + responses,
            }), flush=True)
        assert len(candidates) == 1 and all(len(pins) == 1 for pins in reviews.values())


if __name__ == "__main__":
    main()
