"""Measure projected MCP reads of an unchanged function and its callers."""

import argparse
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from throughput import EXAMPLES, call, seed, wire
from throughput_pipeline_reference import PipelinedClient


FIELDS = ('resolved_interface', 'obligations', 'dependencies')


def measured(client, operation):
    before = wire(client)
    result = operation()
    after = wire(client)
    return result, {key: after[key] - previous for key, previous in before.items()}


def separate_reads(client, view):
    projected_node = {}
    for field in FIELDS:
        projected_node.update(call(client, 'query', fields=[field], **view))
    return projected_node, call(client, 'dependents', limit=20, **view)


def projected_reads(client, view):
    return (call(client, 'query', fields=list(FIELDS), **view),
            call(client, 'dependents', limit=20, **view))


def denied_reads(command, view):
    denial = []
    for allowed, excluded in [('graph.dependents', 'graph.query'), ('graph.query', 'graph.dependents')]:
        with PipelinedClient([*command, '--tools', allowed]) as client:
            for operation in (separate_reads, projected_reads):
                try:
                    operation(client, view)
                except RuntimeError as error:
                    assert f'Unknown tool: {excluded}' in str(error)
                    denial.append(excluded)
                else:
                    raise AssertionError(f'Restricted client could call {excluded}')
    return denial


def run(graphc, graph_mcp, work):
    database = work / 'inspection.sqlite'
    changes = json.loads((EXAMPLES / 'release.json').read_text())['changes']
    changes += json.loads((EXAMPLES / 'release-api.json').read_text())['changes']
    revision = seed(graphc, database, changes, policy='release')
    view = {'id': changes[0]['args']['id'], 'snapshot': revision}
    command = [graph_mcp, '--db', database, '--structured-only', '--policy', 'release']
    with PipelinedClient([*command, '--tools', 'graph.query,graph.dependents']) as client:
        expected, separate = measured(client, lambda: separate_reads(client, view))
        actual, combined = measured(client, lambda: projected_reads(client, view))
    assert expected == actual
    node, incoming = actual
    assert node['obligations'] and incoming['commit'] == revision
    assert any(row['name'] == 'twice' for row in incoming['items'])
    assert separate['requests'] == separate['responses'] == 4
    assert combined['requests'] == combined['responses'] == 2
    assert combined['request_bytes'] < separate['request_bytes']
    assert combined['response_bytes'] < separate['response_bytes']
    return {'snapshot': incoming['snapshot'], 'commit': revision, 'fields': FIELDS, 'callee': node['name'],
            'separate': separate, 'projected': combined, 'rejected_tools': denied_reads(command, view)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bin', type=Path, help='directory containing graphc and graph-mcp')
    args = parser.parse_args()
    if args.bin:
        graphc, graph_mcp = (args.bin.resolve() / name for name in ('graphc', 'graph-mcp'))
    else:
        graphc, graph_mcp = (shutil.which(name) for name in ('graphc', 'graph-mcp'))
    if not graphc or not graph_mcp:
        parser.error('set --bin or add graphc and graph-mcp to PATH')
    with TemporaryDirectory(prefix='graphc-inspection-') as directory:
        print(json.dumps(run(graphc, graph_mcp, Path(directory)), sort_keys=True))


if __name__ == '__main__':
    main()
