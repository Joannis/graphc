# RFC 0170 — Compact ASCII arena storage

Text length, capacity, indices, and slice offsets count Unicode scalars. The
canonical transfer representation remains a sequence of big-endian scalar
words, while emit and buffered adapter I/O use strict UTF-8. Arena layout
flags are private to the runtime and cannot be supplied by a graph or appear
in an exported descriptor or nested value.

An explicit empty text allocation reserves one byte per scalar of capacity.
An ASCII UTF-8 conversion stores one byte per scalar as well. Text imported
from canonical argument frames and text literals keep their existing scalar
layout and charge. UTF-8 with non-ASCII scalars uses four bytes per scalar.
NUL is a scalar and participates in the same rules as other ASCII.

A write of a non-ASCII scalar or a bulk append from a wide source promotes a
compact owner. An empty append never promotes. Promotion and any growth
reserve space together before changing the collection. A failed
recoverable write keeps the previous capacity, contents, and arena charges.
Promotion keeps the ticket and visits existing bytes backwards to expand in
place. The runtime recalculates table probes and equality by scalar values
regardless of the key layout. Relocations leave descriptor offsets in
scalar units. Clearing a promoted owner keeps its reserved layout.

Used and high-water counts reflect the physical reservation and descriptor
bytes. Capacity continues to report available scalar positions, with
promotion subject to the budget. The symbolic arena tracks width when it
reasons about allocation, growth, promotion, and release. Runtime operations
outside the symbolic arena model retain their existing restrictions.
Artifacts and observations use revisioned build stamps that include the
runtime implementation and semantic accounting. The canonical wire format
and package recipes remain compatible.

## Borrowing validated input

A host can opt into input-backed ASCII owners when its input buffer lives
through result serialization and arena release. Converting a nonempty ASCII
slice then takes a descriptor and reserves no payload. Streaming workers
that recycle pages and public arena callers use copied storage by default.
Conversion scans the entire slice
before it may return a text owner. This preserves UTF-8 validation when
later consumers take a smaller window. The ticket is still an owner.
Any operation that modifies the payload first reserves independent arena
storage and copies the original contents. A mutation that does not fit
fails before the original contents change. Clearing an owner discards its
logical contents and retains its scalar capacity. Non-ASCII input
continues through strict UTF-8 decoding into the arena.

Result validation still checks canonical scalar bytes and descriptor counts.
For an ASCII result the transfer proves at least the descriptor charge.
It cannot distinguish a compact copy from an immutable input-backed owner.
