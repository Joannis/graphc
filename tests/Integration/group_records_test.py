"""Scalable collection acceptance test. Only the reference uses Python data structures."""

import argparse
import json
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples"))
from agent import Client
from group_records import GROUP, PARSE, REPORT, SERIALIZE, program

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
parser.add_argument("--cc", default="/usr/bin/cc")
parser.add_argument("--extended", action="store_true", help="fill the 16 MiB input window")
options = parser.parse_args()
tools = options.bin
budget = 9 * 1024**2
small = 2 * 1024**2


def dataset():
    rows = bytearray()
    groups = defaultdict(lambda: [0, 0])
    for i in range(360_000):
        key = i * 397 % 2048
        value = (i * 73 + 314) % 100_000
        rows.extend(f"{key},{value}\n".encode())
        groups[key][0] += 1
        groups[key][1] += value
    expected = b"".join(
        f"{key},{count},{total}\n".encode() for key, (count, total) in sorted(groups.items())
    )
    assert len(rows) > 3 * 1024**2 and len(expected) > 32768
    return bytes(rows), expected


with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "records.sqlite"

    def run(*args, data=b"", error=False, raw=False):
        child = subprocess.run(
            [tools / "graphc", args[0], db, "-O2", "--timeout-ms", "30000", *args[1:]],
            input=data,
            capture_output=True,
            check=False,
            timeout=60,
        )
        assert (child.returncode != 0) == error, (child.stderr, child.stdout[:1500])
        if error:
            assert not child.stdout, child.stdout[:100]
            return json.loads(child.stderr)
        assert not child.stderr, child.stderr
        return child.stdout if raw else json.loads(child.stdout)

    assert run("apply", data=json.dumps(program()).encode())["ok"]
    dataset_bytes, expected = dataset()
    entry = ("run", "--entry", "report", "--stdin", "--memory-bytes")
    cold = run(*entry, str(budget), data=dataset_bytes)
    warm = run(*entry, str(budget), data=dataset_bytes)
    fresh = run(*entry, str(budget), "--no-cache", data=dataset_bytes)
    assert warm["stats"]["compilation_executions"] == 0
    assert fresh["stats"]["compilation_executions"] == 5
    for result in (cold, warm, fresh):
        assert result["stats"]["jit_links"] == 1
        assert result["input"]["bytes"] == len(dataset_bytes)
        assert result["result"] == len(expected)
        assert result["output"] == cold["output"]
        assert result["memory"] == {
            "budget_bytes": budget,
            "allocations": 3,
            # Two live descriptors, a 524288-row vector and 2048 hash entries
            # with two 32-bit index slots per entry.
            "peak_bytes": 2 * 48 + 524288 * 16 + 2048 * 32,
        }
    assert run(*entry, str(budget), "--stdout", data=dataset_bytes, raw=True) == expected
    for opts in ([], ["--no-cache"]):
        failure = run(*entry, str(small), *opts, "--stdout", data=dataset_bytes, error=True)
        assert failure["error"] == "allocation" and failure["node"] == PARSE, failure
        assert failure["location"]["operation"] == "push"
    for broken in (b"1,2", b"1,2,3\n", b",8\n", b"2,\n", b"1,a\n", b"1234567890,3\n"):
        assert run(*entry, "512", "--stdout", data=broken, error=True)["error"] == "assertion"
    assert run(*entry, "96", "--stdout", raw=True) == b""

    if options.extended:
        # Four scrambled permutations of the same keys fill the entire
        # input window. All keys occur once per pass (the multiplier is odd).
        keys = 1 << 18
        source = bytearray()
        for value in range(1, 5):
            for i in range(keys):
                source.extend(f"{i * 91453 % keys:07d},{value:07d}\n".encode())
        assert len(source) == 16 * 1024**2
        exact = 2 * 48 + 4 * keys * 16 + keys * 32
        large_output = b"".join(f"{key},4,10\n".encode() for key in range(keys))
        large = run(*entry, str(exact), data=source)
        assert large["memory"] == {"budget_bytes": exact, "allocations": 3, "peak_bytes": exact}
        assert large["result"] == len(large_output)
        assert run(*entry, str(exact), "--stdout", data=source, raw=True) == large_output
        bad = run(*entry, str(exact - 1), "--stdout", data=source, error=True)
        assert bad["error"] == "allocation" and bad["node"] == GROUP, bad
        assert bad["location"]["operation"] == "insert"
        print(
            f"{keys * 4} rows, {keys} groups, {len(large_output)} output bytes, {large['memory']}"
        )

    # The same workload crosses the bounded MCP upload and output-page APIs.
    with Client(
        tools / "graph-mcp",
        db,
        "-O2",
        "--structured-only",
        "--timeout-ms",
        "30000",
        "--memory-bytes",
        str(budget),
    ) as client:
        assert client.call("describe", topic="memory")["memory_bytes"] == budget
        digest = client.upload(dataset_bytes)

        def execute(**options):
            return client.call("execute", id=REPORT, input_digest=digest, args=[], **options)

        assert execute(memory_bytes=budget + 1, error=True)["error"] == "limit"
        assert execute(memory_bytes=small, error=True)["error"] == "allocation"
        result = execute()
        assert result["memory"] == cold["memory"] and result["result"] == len(expected)
        page = result["output"]
        output = page["data"].encode()
        while "next" in page:
            page = client.call("output", digest=page["digest"], offset=page["next"])
            output += page["data"].encode()
        assert output == expected

    # Native artifacts only run as separate processes. The exact same arena
    # and bridge execute in a standalone command and a caller-supplied region.
    for amount in (budget, small):
        executable = Path(work) / str(amount)
        artifact = run(
            "build", "--entry", "report", "--exe", executable, "--memory-bytes", str(amount)
        )
        assert artifact["memory_bytes"] == amount
        job = subprocess.run(
            [executable], input=dataset_bytes, capture_output=True, check=False, timeout=60
        )
        if amount == budget:
            assert job.returncode == 0 and not job.stderr and job.stdout == expected, job.stderr
        else:
            assert job.returncode == 2 and not job.stdout
            assert json.loads(job.stderr)["error"] == "allocation"

    package = Path(work) / "package"
    run("build", "--library", package)
    header, *members = map(json.loads, (package / "manifest.jsonl").read_text().splitlines())
    assert header["format"] == 2
    lookup = {member["id"]: member for member in members}
    parse, group, serialize = lookup[PARSE], lookup[GROUP], lookup[SERIALIZE]
    data_type = parse["c_params"][1]
    rows = parse["c_result"]
    groups = group["c_result"]
    buffer = serialize["c_result"]
    host = package / "client.c"
    host.write_text(f"""
#include "graphc.h"
#include <assert.h>
int main(void) {{
  uint8_t bytes[1024];
  GCMemory m;
  assert(!graphc_init(&m,bytes,sizeof bytes,NULL,0,NULL,0,NULL));
  const uint8_t text[]="9,5\\n2,1\\n9,7\\n";
  {data_type} input;
  assert({data_type}_init(&m,text,UINT64_MAX,&input)==GC_ALLOCATION);
  assert(!graphc_used(&m));
  assert(!{data_type}_init(&m,text,sizeof(text)-1,&input));
  {rows} records={parse["c_function"]}(&m,input);
  assert({rows}_length(records)==3 && {rows}_at(records,2).f_value==7);
  assert(!graphc_release(&m,input.ticket));
  {group["c_params"][1]} read_rows={{&m,records.ticket,0,3}};
  {groups} totals={group["c_function"]}(&m,read_rows);
  assert({groups}_length(totals)==2 && {groups}_at(totals,0).f_key==2);
  assert(!graphc_release(&m,records.ticket));
  {serialize["c_params"][1]} read_groups={{&m,totals.ticket,0,2}};
  {buffer} encoded={serialize["c_function"]}(&m,read_groups);
  assert(!graphc_release(&m,totals.ticket));
  const uint8_t expected[]="2,1,1\\n9,2,12\\n";
  assert({buffer}_length(encoded)==sizeof(expected)-1);
  for (uint64_t i=0;i<sizeof(expected)-1;++i)
    assert({buffer}_at(encoded,i)==expected[i]);
  assert(!graphc_release(&m,encoded.ticket));
  assert(!graphc_used(&m) && m.allocations==4 && m.peak<=sizeof bytes);
  return 0;
}}
""")
    client = package / "client"
    subprocess.run(
        [
            options.cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-O2",
            host,
            header["guards"],
            header["memory_runtime"],
            header["archive"],
            "-o",
            client,
        ],
        cwd=package,
        check=True,
        timeout=60,
    )
    subprocess.run([client], check=True, timeout=60)
    print(f"{len(dataset_bytes)} input bytes, {len(expected)} output bytes, {cold['memory']}")
