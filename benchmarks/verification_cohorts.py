#!/usr/bin/env python3
"""Compare independent and overlapping immutable MCP verification reports."""

import argparse
import json
from pathlib import Path
from statistics import median
import sys
from tempfile import TemporaryDirectory
from time import perf_counter, sleep
from uuid import NAMESPACE_OID, uuid5

from throughput import EXAMPLES, FIXTURE, PipelinedClient, call, seed, tool_params, value


def scaled_changes(count):
    template = json.loads(FIXTURE.read_text())["changes"]
    result = template + json.loads((EXAMPLES / "release-api.json").read_text())["changes"]
    for copy in range(1, count):
        source = json.dumps(template)
        for change in template:
            identifier = change["args"]["id"]
            source = source.replace(identifier, str(uuid5(NAMESPACE_OID, f"{identifier}/{copy}")))
        result.extend(json.loads(source))
    return result


def report_content(report):
    return {key: item for key, item in report.items() if key != "stats"}


def batch(client, requests):
    identifiers = [client.request("tools/call", params) for params in requests]
    return [client.wait(identifier) for identifier in identifiers]


def verified_batch(client, requests):
    return [value(reply) for reply in batch(client, requests)]


def validations(report):
    return report["stats"]["cache_validations"]


def coalesced(report):
    return report["stats"].get("coalesced_verification", 0)


def report_all_independent(reports):
    assert all(validations(report) > 0 and not coalesced(report) for report in reports)


def negotiated_verification_reports(client, request):
    metadata = {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                "io.modelcontextprotocol/clientCapabilities": {"extensions": {"io.modelcontextprotocol/tasks": {}}}}
    replies = batch(client, [{**request, "_meta": metadata}] * 2)
    assert all(reply["resultType"] == "task" for reply in replies)
    assert len({reply["taskId"] for reply in replies}) == 2
    reports = []
    for reply in replies:
        params = {"_meta": metadata, "taskId": reply["taskId"]}
        deadline = perf_counter() + 10
        while perf_counter() < deadline:
            task = client.rpc("tasks/get", params)
            if task["status"] == "completed":
                reports.append(value(task["result"]))
                break
            assert task["status"] == "working", task
            sleep(task["pollIntervalMs"] / 1000)
        else:
            raise TimeoutError("negotiated verification did not complete")
    return reports


def pure_burst(bin_dir, workspace, expected_mode):
    db = workspace / "pure.sqlite"
    previous = seed(bin_dir / "graphc", db, scaled_changes(16), "release")
    fixture = scaled_changes(32)
    unchanged_prefix = len(scaled_changes(16))
    snapshot = seed(bin_dir / "graphc", db, fixture[unchanged_prefix:], "release")
    assert snapshot > previous
    standard_command = [bin_dir / "graph-mcp", "--db", db, "--structured-only", "--policy", "release"]
    command = [*standard_command, "--no-mutation-testing"]
    request = tool_params("verify", snapshot=snapshot, verbose=True)
    measurements = []
    with PipelinedClient(command, timeout=60) as client:
        initial = value(client.rpc("tools/call", request))
        expected = report_content(initial)
        assert expected["obligations"] == 192 and validations(initial) > 0
        for _ in range(5):
            began = perf_counter()
            reports = verified_batch(client, [request] * 8)
            elapsed = (perf_counter() - began) * 1000
            assert all(report_content(report) == expected for report in reports)
            assert all(not report["stats"]["query_executions"] for report in reports)
            assert all(not report["stats"]["external_calls"] for report in reports)
            if expected_mode == "cohort":
                assert [coalesced(report) for report in reports] == [0] + [1] * 7
                assert all(not validations(report) and report["stats"]["queries"] == {}
                           for report in reports[1:])
            else:
                report_all_independent(reports)
            measurements.append((round(elapsed, 3), sum(map(validations, reports))))

        if expected_mode == "cohort":
            negotiated = negotiated_verification_reports(client, request)
            report_all_independent(negotiated)
            assert all(report_content(report) == expected for report in negotiated)

        sequential = [value(client.rpc("tools/call", request)) for _ in range(2)]
        report_all_independent(sequential)
        old = tool_params("verify", snapshot=previous, verbose=True)
        varied_policy = tool_params("verify", snapshot=snapshot, verbose=True, policy="default")
        for different in (old, varied_policy):
            reports = verified_batch(client, [request, different, request])
            report_all_independent(reports)
            assert report_content(reports[0]) == report_content(reports[2]) == expected
            assert report_content(reports[1]) != expected
        implicit = tool_params("verify", verbose=True)
        timed = {**request, "_meta": {"graphc/timeoutMs": 60000}}
        independent = verified_batch(client, [timed] * 8)
        report_all_independent(independent)
        assert all(report_content(report) == expected for report in independent)
        assert all(not report["stats"]["query_executions"] for report in independent)
        independent_validations = sum(map(validations, independent))
        tx = call(client, "begin")["tx"]
        draft = tool_params("verify", tx=tx, verbose=True)
        for distinct in (implicit, draft):
            report_all_independent(verified_batch(client, [distinct] * 2))
        call(client, "abort", tx=tx)

        unsatisfied = tool_params("verify", snapshot=snapshot, verbose=True, policy="tested")
        rejected = batch(client, [unsatisfied] * 2)
        reports = [reply["structuredContent"] for reply in rejected]
        assert all(reply["isError"] and not report["ok"] and report["diagnostics"]
                   for reply, report in zip(rejected, reports))
        report_all_independent(reports)
        bad_policy = tool_params("verify", snapshot=snapshot, verbose=True, policy="unknown")
        failures = batch(client, [bad_policy] * 2)
        assert all(reply["isError"] and reply["structuredContent"]["error"] == "policy"
                   for reply in failures), failures

        active = client.request("tools/call", request)
        cancelled = client.request("tools/call", request)
        surviving = client.request("tools/call", request)
        client.notify("notifications/cancelled", {"requestId": cancelled})
        assert client.rpc("ping", {}) == {}
        assert report_content(value(client.wait(active))) == expected
        assert report_content(value(client.wait(surviving))) == expected
        try:
            client.wait(cancelled, timeout=0.15)
        except TimeoutError:
            pass
        else:
            raise AssertionError("cancelled queued verification produced a reply")

    grants = workspace / "grants.json"
    grants.write_text(json.dumps({"format": "graphc.capabilities/1", "grants": {"benchmark.verify": {
        "interface": {"params": ["i64"], "result": "i64"}, "timeout_ms": 1000, "max_calls": 1,
        "command": [sys.executable, "-c", "raise RuntimeError('unused verification grant')"],
    }}}))
    with PipelinedClient([*command, "--capabilities", grants], timeout=60) as client:
        report_all_independent(verified_batch(client, [request] * 4))
    with PipelinedClient([*command, "--no-cache"], timeout=60) as client:
        fresh = verified_batch(client, [request] * 2)
        assert all(report_content(report) == expected for report in fresh)
        assert all(not coalesced(report) and report["stats"]["query_executions"] > 0 for report in fresh)
    if expected_mode == "cohort":
        with PipelinedClient(standard_command, timeout=60) as client:
            with_mutations = verified_batch(client, [request] * 2)
            report_all_independent(with_mutations)
            assert all(report["mutation_testing"]["status"] == "completed" for report in with_mutations)
            opted_out = {**request, "arguments": {**request["arguments"], "mutation_testing": False}}
            reports = verified_batch(client, [opted_out] * 4)
            assert [coalesced(report) for report in reports] == [0, 1, 1, 1]
            assert all(report_content(report) == expected for report in reports)
    return {"obligations": expected["obligations"], "batches_ms_and_validations": measurements,
            "p50_ms": round(median(row[0] for row in measurements), 3),
            "independent_batch_cache_validations": independent_validations,
            "fresh_queries": [report["stats"]["query_executions"] for report in fresh],
            "independent": ["sequential", "different snapshots", "different policies", "implicit head",
                            "draft", "timed", "errors", "unsatisfied policy", "cancelled", "grants", "no cache"] +
                           (["negotiated Tasks"] if expected_mode == "cohort" else [])}


def effectful_burst(bin_dir, workspace):
    results = {}
    for fixture in ("html", "sensor"):
        db = workspace / f"{fixture}.sqlite"
        snapshot = seed(bin_dir / "graphc", db, json.loads((EXAMPLES / f"{fixture}.json").read_text())["changes"])
        command = [bin_dir / "graph-mcp", "--db", db, "--structured-only", "--policy", "tested",
                   "--no-mutation-testing"]
        request = tool_params("verify", snapshot=snapshot, verbose=True)
        with PipelinedClient(command, timeout=60) as client:
            expected = report_content(value(client.rpc("tools/call", request)))
            reports = verified_batch(client, [request] * 4)
            report_all_independent(reports)
            assert all(report_content(report) == expected for report in reports)
            assert all(not report["stats"]["external_calls"] for report in reports)
            results[fixture] = list(map(validations, reports))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--expect", choices=("baseline", "cohort"), required=True)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="graphc-verification-cohorts-") as temp:
        bin_dir = args.bin.resolve()
        workspace = Path(temp)
        print(json.dumps({"mode": args.expect, "effectful": effectful_burst(bin_dir, workspace),
                          "pure": pure_burst(bin_dir, workspace, args.expect)}, sort_keys=True))


if __name__ == "__main__":
    main()
