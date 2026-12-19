# RFC 0123 — Bounded scalar grids in isolated workers

## Motivation

A tensor operation can have thousands of independent invocations. Splitting
each into ordinary 256-case calls incurs repeated process setup and linking.
Widening the ordinary row count alone would truncate guard indices and
violate reply and external-call limits.

## Supplemental protocol

Keep ordinary worker protocol 13 and the object ABI unchanged.
`graph-runner --grid` accepts its normal bounded header with a required
additional `grid` field equal to 1. Accept 1–8192 rows with 1–8 scalar
inputs and one scalar result. No task groups, stream, byte effects, external
calls, memory descriptors or profiling. Keep the 1 MiB header and 256 KiB
reply bounds. Compile and pin every object in the called closure. The
child installs the existing pure execution filter and exits through the
same result and guard paths.

Successful and failed grid replies use GCG followed by byte 1 in place
of the ordinary reply magic. The unsigned result count minus one or guard
row index widens from one byte to two, big endian. All other fields retain
their ordinary layout. Setup failures use the canonical diagnostic. The
supervisor chooses the mode and validates magic, worker stamp, row count,
width, payload length and any guard location before returning a value.

On Metal use the existing isolated compilation and dispatch path with
`graphc.metal-grid/1` for scalar rows only. Require the exact approved
shader digest and CPU comparison for every word, including integers.
Keep ordinary `graphc.metal/2` products limited to 256 rows. Pin the
reference CPU closure too. A common absolute deadline applies across
dispatches and reference work. The worker implementation stamp covers
the protocol, CPU path and Metal source. No graph operation accepts raw
object bytes or shader text.

The runner test exercises the last lane of a full grid, resolves the
guard to the called function and rejects a missing callee pin. Decoder
tests cover truncated and cross-mode packets, malformed index, wrong width,
wrong count and trailing bytes. Grid results are observations only.
