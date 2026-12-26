#!/usr/bin/env python3
"""Benchmark permutation() from lib/API/Merge.cpp.

argv[1] is the path of ONE version of lib/API/Merge.cpp.
Reads that exact file, extracts the permutation function, compiles and runs
a benchmark, then emits: <elapsed_ms> <checksum>
"""
import hashlib
import os
import subprocess
import sys
import tempfile
import time


def extract_permutation(source: str) -> str:
    """Extract the permutation() function body from Merge.cpp source."""
    lines = source.splitlines()
    start = None
    for i, line in enumerate(lines):
        if 'std::optional<Order> permutation(' in line:
            start = i
            break
    if start is None:
        raise RuntimeError("permutation() not found in source")

    # Find the end of the function by tracking braces
    depth = 0
    end = None
    for i in range(start, len(lines)):
        for ch in lines[i]:
            if ch == '{':
                depth += 1
            elif ch == '}':
                depth -= 1
                if depth == 0:
                    end = i
                    break
        if end is not None:
            break
    if end is None:
        raise RuntimeError("Could not find end of permutation()")

    # Extract the function and its dependencies
    func_lines = lines[start:end + 1]
    return '\n'.join(func_lines)


def build_benchmark(source_path: str) -> tuple[str, str]:
    """Build a standalone benchmark from the permutation function."""
    with open(source_path, 'r') as f:
        source = f.read()

    perm_func = extract_permutation(source)

    # Check if unordered_map is used (optimized version)
    has_unordered_map = 'unordered_map' in source

    # Build a standalone C++ benchmark
    benchmark_code = f'''#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>
#include <unordered_map>
#include <iostream>
#include <iomanip>

using NodeID = uint64_t;

struct Expression {{
    NodeID id;
    std::vector<Expression> operands;
}};

using Order = std::vector<size_t>;

{perm_func}

int main() {{
    // Generate deterministic test data
    const int NUM_TRIALS = 1000;
    const int BASE_SIZE = 512;
    const int BRANCH_SIZE = 512;

    uint64_t checksum = 0;
    auto start = std::chrono::high_resolution_clock::now();

    for (int trial = 0; trial < NUM_TRIALS; ++trial) {{
        Expression base, branch;
        base.id = 1000 + trial;
        branch.id = 2000 + trial;

        // Build base with sequential IDs
        for (int i = 0; i < BASE_SIZE; ++i) {{
            base.operands.push_back({{static_cast<NodeID>(trial * BASE_SIZE + i + 1), {{}}}});
        }}

        // Build branch with shuffled subset of base IDs
        for (int i = 0; i < BRANCH_SIZE; ++i) {{
            int idx = (trial + i) % BASE_SIZE;
            branch.operands.push_back({{static_cast<NodeID>(trial * BASE_SIZE + idx + 1), {{}}}});
        }}

        auto result = permutation(base, branch);
        if (result.has_value()) {{
            for (size_t i = 0; i < result->size(); ++i) {{
                checksum = checksum * 31 + (*result)[i];
                checksum = checksum & 0xFFFFFFFFFFFFFFFF;
            }}
        }} else {{
            checksum = checksum * 31 + 0xDEADBEEF;
            checksum = checksum & 0xFFFFFFFFFFFFFFFF;
        }}
    }}

    auto end = std::chrono::high_resolution_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    double ms = ns / 1e6;

    std::cout << std::fixed << std::setprecision(6) << ms << " " << checksum << std::endl;
    return 0;
}}
'''

    return benchmark_code, 'optimized' if has_unordered_map else 'original'


def main():
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <path-to-Merge.cpp>", file=sys.stderr)
        sys.exit(1)

    source_path = sys.argv[1]
    if not os.path.exists(source_path):
        print(f"File not found: {source_path}", file=sys.stderr)
        sys.exit(1)

    benchmark_code, variant = build_benchmark(source_path)

    with tempfile.TemporaryDirectory() as tmpdir:
        src_file = os.path.join(tmpdir, 'bench.cpp')
        bin_file = os.path.join(tmpdir, 'bench')

        with open(src_file, 'w') as f:
            f.write(benchmark_code)

        # Compile
        compile_result = subprocess.run(
            ['g++', '-std=c++20', '-O2', '-o', bin_file, src_file],
            capture_output=True,
            text=True
        )
        if compile_result.returncode != 0:
            print(f"Compilation failed:\n{compile_result.stderr}", file=sys.stderr)
            sys.exit(1)

        # Run benchmark
        start = time.perf_counter()
        run_result = subprocess.run([bin_file], capture_output=True, text=True)
        elapsed = time.perf_counter() - start

        if run_result.returncode != 0:
            print(f"Benchmark failed:\n{run_result.stderr}", file=sys.stderr)
            sys.exit(1)

        # Parse output
        output = run_result.stdout.strip()
        if not output:
            print("No output from benchmark", file=sys.stderr)
            sys.exit(1)

        # Emit: elapsed_ms checksum
        print(output)


if __name__ == '__main__':
    main()
