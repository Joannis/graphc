#!/usr/bin/env python3
"""Measure repeated release verification on one immutable synthetic MCP snapshot."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import statistics
import subprocess
import tempfile
from threading import Barrier
import time

from throughput import EXAMPLES, FIXTURE, PipelinedClient, tool_params, value

EVIDENCE_FIELDS = ('snapshot', 'checked', 'results', 'diagnostics', 'ok', 'obligations')
COUNTERS = ('query_executions', 'query_reused', 'cache_validations', 'type_checks_carried')
REQUESTS = 8


def measure(client, commit, *, mode, start_barrier=None):
    if start_barrier is not None:
        start_barrier.wait()
    started = time.perf_counter_ns()
    pending = [client.request('tools/call', tool_params('verify', snapshot=commit, verbose=True))
               for _ in range(REQUESTS)]
    replies, durations = [], []
    for request in pending:
        replies.append(value(client.wait(request)))
        durations.append(time.perf_counter_ns() - started)

    evidence = {key: replies[0][key] for key in EVIDENCE_FIELDS}
    assert evidence['ok'] and evidence['obligations'] > 0
    assert all({key: row[key] for key in EVIDENCE_FIELDS} == evidence for row in replies)
    assert all(not row['stats']['external_calls'] for row in replies)
    counters = {key: [row['stats'].get(key, 0) for row in replies] for key in COUNTERS}
    return {
        'mode': mode, 'snapshot': evidence['snapshot'], 'requests': len(replies),
        'obligations': evidence['obligations'], 'median_completion_ms': round(statistics.median(durations) / 1e6, 3),
        'batch_ms': round(durations[-1] / 1e6, 3), **counters,
    }, evidence


def verify_profiles(tools, database):
    changes = json.loads(FIXTURE.read_text())['changes']
    changes += json.loads((EXAMPLES / 'release-api.json').read_text())['changes']
    seed = subprocess.run([tools / 'graphc', 'apply', database, '--policy', 'release', '--allow-spec-changes', '--no-cache'],
                          input=json.dumps({'changes': changes}), text=True, capture_output=True, timeout=60, check=True)
    commit = json.loads(seed.stdout)['committed']
    command = [tools / 'graph-mcp', '--db', database, '--structured-only', '--policy', 'release']
    with PipelinedClient(command, timeout=40) as client:
        initial, expected = measure(client, commit, mode='enabled-initial')
        repeated, warmed = measure(client, commit, mode='enabled-repeat')
    with PipelinedClient([*command, '--no-cache'], timeout=40) as client:
        fresh, observed = measure(client, commit, mode='disabled-control')
    assert expected == warmed == observed

    started = Barrier(2, timeout=30)

    def shared(index):
        with PipelinedClient(command, timeout=40) as client:
            return measure(client, commit, mode=f'enabled-shared-{index + 1}', start_barrier=started)

    with ThreadPoolExecutor(max_workers=2) as agents:
        shared_results = list(agents.map(shared, range(2)))
    assert all(evidence == expected for _, evidence in shared_results)
    return [initial, repeated, fresh, *(metrics for metrics, _ in shared_results)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bin', type=Path, default=Path('build/dev'),
                        help='directory containing the matched graphc, graph-mcp, and graph-runner executables')
    options = parser.parse_args()
    tools = options.bin.resolve()
    if not tools.is_dir() or not all((tools / name).is_file() for name in ('graphc', 'graph-mcp', 'graph-runner')):
        parser.error('--bin must be the directory containing graphc, graph-mcp, and graph-runner')
    with tempfile.TemporaryDirectory(prefix='graphc-immutable-verification-') as directory:
        observed = verify_profiles(tools, Path(directory) / 'shared.sqlite')
        print(json.dumps({'immutable_verify': observed}, sort_keys=True))


if __name__ == '__main__':
    main()
