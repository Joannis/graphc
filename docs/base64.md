# Building a Base64 filter through MCP

[The example agent](../examples/base64_filter.py) builds a standalone
[RFC 4648 Base64](https://www.rfc-editor.org/rfc/rfc4648.html#section-4)
encoder. It uses the standard alphabet with padding, no line wrapping
and no trailing newline. The Python program builds graph operations.
Encoding runs in the GraphC-generated code.

```sh
work=$(mktemp -d)
db="$work/encoder.sqlite"
python3 examples/base64_filter.py --bin build/release --db "$db"
printf foobar | build/release/graphc run "$db" -O2 --stdin
build/release/graphc build "$db" -O2 --solver-ms 30000 --solver-rlimit 30000000 --policy release --exe "$work/encode"
printf foobar | "$work/encode" > "$work/data.b64"
```

The structured command returns 8 with `output.data` equal to `Zm9vYmFy`.
The native program writes exactly those eight bytes. Add `--stdout` to
the isolated command for the same behavior on a pipe. A successful build
performs three ordinary compilations and three independent reproduction
checks on a cold release store. Repeating verification in a new process
checks the existing evidence without running the tests or solvers.
Keep the example's `--solver-ms 30000 --solver-rlimit 30000000` on verification and release builds.
The proof covers every position as well as loop bounds. The launcher
selects a higher work limit than the default for this example. Changing
either budget changes the solver query identity.

## Three compilation units

| Function | Effect | Responsibility |
| --- | --- | --- |
| `write_digit` | output | Turn one six-bit index into one character using range checks and arithmetic. |
| `write_group` | input and output | Load one to three bytes at a valid offset, pack a 24-bit word and emit four ordered characters. |
| `main` | input and output | Reject oversized inputs and iterate over groups. Return the number of bytes written. |

A maximum of 12 MiB of input fits the [16 MiB output budget](rfcs/0023-output.md).
The entry checks that limit before emitting anything. The caller initializes
a new output buffer for each execution. The C wrapper additionally accepts
a capacity and returns a byte count. A host supplying less memory can hit an
output guard earlier.

## What is checked

- The digit contract specifies the character using an independent table
  for every input from 0 to 63. It requires exactly one output byte equal
  to both the table entry and the return value.
- The group contract requires a valid starting offset. It constructs its
  expected indices directly from adjacent bytes and checks all four output
  positions, including padding. It assumes the digit contract. The first
  proof must be established before the second can be reused.
- The entry's [loop invariant](rfcs/0026-loop-invariants.md) establishes
  that after `k` iterations the accumulator and output length are both
  `4 * k`. Under the group contract, the solver checks every call offset
  and remaining capacity and proves a result and output length of
  `4 * ceil(input_length / 3)` for every input up to 12 MiB. For every
  completed group `i`, the [proof index](rfcs/0033-proof-index.md)
  checks all four output bytes starting at `4 * i` against the individual
  bit positions of the input starting at `3 * i`, including padding.
  The final postcondition requires that mapping for the entire output.
  This proof covers the graph under GraphC's executable semantics. The
  compiler, ABI and host runtime still require independent validation.
- Ten attached tests include [the empty string and short RFC vectors](https://www.rfc-editor.org/rfc/rfc4648.html#section-10),
  high bytes and a nonzero offset. The release policy also reproduces
  the three individual objects. The critical policy checks that every
  function has a proven contract.
- The [integration test](../tests/Integration/base64_test.py) compares
  generated programs with Python's standard library. It changes a padding
  byte in a draft. The result length stays four. A concrete output mismatch
  and an abstract model both prevent publication. Restoring the original
  expression through MCP reuses the initial evidence. A second fault
  repeats the first group in place of the second. The entry proof detects
  the wrong group even though both helpers remain correct and the encoded
  output has the required length.

Run the extended comparison to include 12 MiB and the two immediately
preceding lengths. The [replay tool](rfcs/0021-smt-replay.md) checks the
three exported claims using a separately started solver.

```sh
python3 tests/Integration/base64_test.py --bin build/release --extended
build/release/graphc verify "$db" --policy critical -O2 --solver-ms 30000 --solver-rlimit 30000000
python3 examples/replay.py --bin build/release --db "$db" --solver z3
```
