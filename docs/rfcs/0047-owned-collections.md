# RFC 0047 — Owned collections, borrowing and memory budgets

GraphC needs storage that grows with a program's data. A record parser can
accumulate hundreds of thousands of rows before it knows the number of
distinct keys. Reserving every possible row in a function signature would
also reserve space on every call. This design keeps the [inline
formats](0043-dynamic-values.md) and adds an explicit `memory` effect,
invocation-local allocations, lexical loans and a bounded runtime.

## Types and data

Add `"memory"` to the sorted effect list on a function using these
types or operations and on every caller. A reader and writer declares
`["input","memory","output"]`. Missing effects are checking errors.
`graph.describe` with topic `memory` gives a machine-readable example.

| Owner type | Argument or returned data | Element read by `at` or `each` | Bytes per reserved entry |
| --- | --- | --- | ---: |
| `{"vector":T}` | Array of `T` | `T` | `8 × width(T)` |
| `"string"` | UTF-8 string | Unicode scalar as `i64` | 4 |
| `"bytes"` | `{"hex":"00ff"}` | Byte as `i64` | 1 |
| `{"map":[K,V]}` | Array of `{"key":k,"value":v}` | Record with fields `key` and `value` | `8 × (width(K) + width(V)) + 8` |
| `{"set":K}` | Array of unique keys | `K` | `8 × width(K) + 8` |

Each allocation also consumes 48 bytes, including an empty one. Vector
items and table entries are inline values of at most 64 words per entry.
This includes composite keys, fixed arrays, records, bounded strings,
bounded vectors, enums and results. Equality for keys compares the
canonical words, including padding. Imports reject duplicate keys.
Strings count Unicode scalars, including zero, independently of UTF-8 byte
length. A byte buffer accepts paired hex digits of either case and returns
lowercase hex. `{"vector":"u8"}` has typed `u8` elements. Choose `"bytes"`
for packed data.

`{"view":T}` denotes an immutable loan of an owner of type `T`.
`{"mut":T}` denotes exclusive access. Both accept the same host data
as `T`. A call from the worker imports a distinct allocation per such
argument and releases the host-owned loans after the call. A graph
caller lends its existing storage directly. Changes to a mutable loan are
visible to that graph caller. An agent passing a JSON argument by value
can observe changes through the result or emitted bytes.

Owners are legal as parameters, results and locals. Loans are legal as
parameters and scoped bindings. `"range"` is a local pair of start and
length. Keep descriptors out of inline aggregates, constants, literals,
external call signatures and recordings. A loan or range cannot be a
function result. Direct comparison of descriptors is ill-typed.
Type references resolve inside collection descriptions, including `alloc`.
Changes to a shared element type invalidate its users even if a descriptor
still occupies the same number of words.

## Ownership and lifetime

The checker tracks live, moved and borrowed bindings on the typed
expression tree. It also produces a cleanup plan for lowering. A place is
a bound `arg` or `local`. Bind temporary owners with `let` before reading,
borrowing or transferring them. New allocations and owned call results
already transfer directly into their destination.

| Expression | Semantics |
| --- | --- |
| `["alloc",T,n]` | Create an empty owner of type `T` with capacity `n`. |
| `["try_alloc",["alloc",T,n],yes,no]` | On success run `yes` with the new owner at local 0. On allocation failure run `no` in the original scope. Both branches have the same type. |
| `["move",p]` | Transfer ownership of `p` into a binding, argument, accumulator or result. |
| `["drop",p]` | Release `p` early and return `0`. |
| `["borrow",p]` | Create a read-only view over the live contents. |
| `["mut",p,body]` | Lend an owner exclusively as local 0 for `body` and yield the body's result. |
| `["input_view"]` | Borrow the immutable input as bytes with no arena allocation. Requires `input`. |
| `["slice",s,start,count]` | Borrow a subrange without copying. A numeric range yields another range. |

The following function body appends one byte to an owned argument when
space permits. It returns the original contents if growth fails. The
initializer of the inner `let` ends the exclusive loan before the move.

```json
["let",
  ["mut", ["arg", 0], ["try_push", ["local", 0], 65]],
  ["move", ["arg", 0]]]
```

Multiple read loans may overlap. Each loan prevents a conflicting write,
transfer or release until its last enclosing operation or lexical binding
ends. A slice of a slice retains the original loan. A `mut` binding
suspends all direct use of its owner. It may read, lend a shared view
temporarily or lend exclusive access to a callee. It cannot itself be
copied, moved, dropped or returned. Keep argument loans live through
evaluation of later operands and the call. Reject duplicate exclusive
arguments or a shared and exclusive argument for the same storage. A
store evaluates the key, index and value before writing, so a map update
may read the previous value through the same mutable binding.

`if` and `try_alloc` must agree on which incoming owners they consume.
A loop cannot consume captured owners. A loop may transfer its own
accumulator to the next iteration. Unconsumed owners are released
deterministically on scope exit, including a replaced accumulator after
its successor is ready, and parameters in reverse order. A consumed
binding cannot be used again. The checker reports `ownership`, `moved`,
`borrow` or `lifetime` with an expression location. A worker guard ends
the invocation and discards the whole region. A successful worker case
must have no live allocations after exporting the result and retiring
the imported loans.

Extracting a computation with `graph.extract` or `graph.refactor` can
capture a read-only owner by borrowing it at the call site. A captured
view exposes length as capacity. Reject an extraction that would lose
the owner's spare-capacity observation or transfer a captured owner.

## Access, update and iteration

Operands evaluate once in source order. The indexes, counts, capacities
and lengths below are `i64`. A read receiver can be an owner, an immutable
view or an exclusive binding. A write receiver `m` must be exclusive.

| Expression | Result and checks |
| --- | --- |
| `["length",s]` | Number of live elements or entries. |
| `["capacity",s]` | Reserved entries of an owner or mutable loan. An immutable view exposes only its length. |
| `["at",s,i]` | Read element `i` with `0 ≤ i < length`, including the dense entries of a table. |
| `["range",lo,hi]` | Integers from `lo` up to but excluding `hi`. Require `0 ≤ lo ≤ hi`. |
| `["each",s,initial,step]` | Iterate in index order. Within `step`, local 0 is the accumulator, 1 the current element and 2 the zero-based index. Return the final accumulator. |
| `["reserve",m,n]` | Raise capacity to at least `n`. Return capacity. |
| `["push",m,v]` | Append a sequence element and return length. |
| `["extend",m,s]` | Append a distinct sequence of the same storage type. Return length. |
| `["put",m,i,v]` | Replace a live sequence element. Return length. |
| `["insert",m,k,v]` or `["insert",m,k]` | Upsert a map entry or add a set key. Return true for a new key. |
| `["remove",m,k]` | Remove a key. Return whether it was present. |
| `["contains",s,k]` | Test map or set membership. |
| `["get",s,k]` or `["get_or",s,k,d]` | Look up a map value. A missing key raises `missing_key` or selects the eagerly evaluated default `d`. |
| `["sort",m]` | Sort ascending by scalar or enum element, or table key. Return length. |
| `["sort_by",m,"field"]` | Sort by a scalar or enum field of a record element or key. Return length. |
| `["clear",m]` | Empty a collection and retain its capacity. Return `0`. |
| `["emit_bytes",s]` | Append bytes or UTF-8 encoded text to output and return bytes written. Requires `output`. |

A slice requires `0 ≤ start ≤ length` and `0 ≤ count ≤ length − start`.
The empty slice at the end is valid. Only vectors, strings, bytes and
ranges support slicing. `each` holds the source loan through the entire
loop. It checks the count against 16,777,216 before evaluating the
initial state. Access, range and iteration failures report `bounds`.
Stores check `byte_range` and `unicode`. Bulk output checks the remaining
writer capacity and reports `output_limit` on overflow.

Tables store dense entries with a deterministic hash of the key and two
32-bit linear-probe buckets per reserved entry. Lookup and insertion have
expected constant cost at a load factor of at most one half. Collisions
can increase work. Entries start in insertion order. Replacement retains
position. Removal moves the last entry into the hole and repairs the probe
cluster. Sorting uses in-place heapsort with bounded scratch, respects
numeric signedness and precision, and rebuilds the index. Equal sort keys
have no stability guarantee. Reads and iteration follow the resulting
dense order.

## Accounting and failure

`--memory-bytes N` sets the CLI or MCP launcher's allocation limit in
bytes. The default is 33,554,432 and the maximum is 134,217,728. Zero is
valid. `graph.execute` accepts `memory_bytes` to lower this limit for the
request. The C++ `Runner::memoryBytes` field supplies the same limit.
A batch shares a deadline and transfers, with a fresh arena and accounting
for each case. The C++ `Runner::executeRows` overload borrows references
to non-contiguous argument arrays for the duration of a call. This lets
the API pack rows directly from a request. Repeating the same array in two
rows still creates independent worker allocations.

The bound is on live graph allocations. Immutable input, captured
output, transfer buffers, code, stacks, the compiler and host
values use separate resources. It is not a process memory limit.

`memory_limit`, `memory_used` and `memory_peak` take no operands and
return the limit, currently reserved bytes and greatest live reservation
in this invocation. JSON execution of a function with `memory` returns a
`memory` object or an ordered array for a batch. For example, the
[grouping workload](../../examples/group_records.py) reports

```json
{"budget_bytes":9437184,"peak_bytes":8454240,"allocations":3}
```

`allocations` counts successful owner creations, including imports.
Reallocation of an existing owner does not create another owner.
`reserve` grows to the requested capacity, preserving a larger existing
capacity. Automatic growth requests at least the new length, normally
doubling capacity. When doubling will not fit, take at least the new
length and otherwise half the remaining available entries, rounded up.
The runtime compares the request with free bytes divided by cost before
multiplication. A negative capacity, exhausted budget or exhausted ticket
space fails allocation. A failed operation leaves the receiver and its
accounting intact. Operand evaluations have already occurred.

`try_push`, `try_extend`, `try_reserve` and `try_insert` have the same
operands as their ordinary forms. They return false on failed growth and
true on success, including replacement of an existing key. `try_alloc`
catches only the allocation itself. Bounds, invalid scalars, missing keys,
guards in operands and later failures in the success branch still fail
the invocation. An unhandled failure aborts the batch. No partial values,
output or memory reports are published. Earlier live external calls can
still have effects as described in [RFC 0044](0044-external-calls.md).

## Representation and worker boundary

[Storage.h](../../include/graphc/Semantics/Storage.h) defines layouts.
[Memory.c](../../lib/Runtime/Memory.c) implements the C11 runtime shared
by the worker and native adapters. A worker reserves the arena before
installing the execution filter. Allocation, growth, sorting, cleanup and
transfer after that point require no system allocator or new syscalls.
The runtime has no tracing collector or global heap. Allocation state
belongs to the invocation.

A region contains contiguous payloads from the low end and an ordered
descriptor table from the high end. A descriptor holds a positive
monotone ticket, format, byte offset, live count, capacity and reserved
payload size. The format consists of kind, inline word count and key
word count starting at bit positions 0, 8 and 16. Graph type equality
also checks the actual types and labels. The runtime binary-searches the
live tickets, validates the requested format and checks the requested
span using subtraction before computing an address. Release closes the
gap. Growing an earlier block moves the suffix in place. Both update
descriptor offsets, with cost proportional to the affected suffix.
Tickets are never reused in a case. A view keeps its position across
relocation. Extending an earlier owner from a later one resolves the
source again after growth. Only live data can be read or exported.

The generated argument frame carries one word for an owner or mutable
loan and three for a view (ticket, start, count). Ranges take two words.
Whole-owner access and the immutable input use reserved runtime
sentinels. Source expressions cannot construct, inspect, compare or
arithmetically modify these words. The compiler provides a hidden memory
context through calls requiring the effect. Each native activation uses
bounded scratch for a runtime command and its operands. The bridge
receives the function UUID and expression site for guard reporting. Raw
pointers stay in the native ABI and runtime.

Worker protocol 10 adds `memory` to the request header. Its value is
null for the old calling conventions. For memory entries it contains

- `budget` in bytes and `params` in frame order. A parameter specifies
  `slot`, `format` and `mode` (`move`, `view` or `mut`).
- `lengths` with one row per case and one byte length per collection
  parameter, and `result` with a format or null for an inline result.

The ordinary frame must have zeros at every descriptor slot. Validate
widths, formats, mode, ordering, non-overlap, row lengths, alignment to
element stride and total size before use. After the header and optional
immutable input, send the concatenated collection contents in case and
parameter order, followed by the object bytes. Transfer bytes verbatim,
text as big-endian 32-bit scalars and inline words as big-endian 64-bit
values. Only active entries cross the boundary. The trusted parent
checks typed values and canonicalizes their representation. The worker
constructs new tickets from the plan and contents. It validates scalar
text and key uniqueness on import. An import that exceeds the budget
reports `allocation` at the entry with site zero.

The reply, external request and external result magics now end in byte
`0x0a`. After the normal result words of each successful memory case
send two unsigned 64-bit words for peak and allocation count. For an
owned result, zero the return word and append a byte length and packed
contents. The optional writer output follows. All lengths and counts
use big endian. Parent and worker bound collection arguments and results
independently to 16 MiB per direction across the batch. This is separate
from the 1 MiB header and 16 MiB each for input and combined output.
Reply code 254 reports a collection transfer overflow. The parent
checks accounting against the budget, imports and returned size, decodes
the full typed data and rejects trailing bytes. Expanded array results
have a separate conservative limit of 1,000,000 host values per batch.
For bulk data prefer `input_view` and `emit_bytes` with `graph.input` and
`graph.output`, or `--stdin --stdout`. Existing JSON transport limits
apply.

## Native applications

Object ABI 8 adds the `graphc_memory` runtime symbol and a memory entry
wrapper taking ordinary frames, input, output and a `GCMemory *` context.
Guards 11, 12 and 13 are `allocation`, `invalid_owner` and `missing_key`.
`byte_range` can now also arise without an output effect. The standalone
`--exe` adapter reserves the chosen budget, sizes its JSON arguments
before import, checks the complete result and emits JSON or raw writer
output. Its process has the same graph guards. Like other native exports
it runs under the invoking application's authority.

`--library` and `--out` containing a memory function write manifest
format 2 with `memory_runtime` naming `graphc_memory.c`. Link that
source and the guard implementation as C11 alongside the objects or
archive. Include `graphc.h` and use the manifest's `c_function`,
`c_params` and `c_result`. A typical arena can be initialized with

```c
uint8_t region[4096];
GCMemory memory;
int error = graphc_init(&memory, region, sizeof region, NULL, 0, NULL, 0, NULL);
```

Check the return code before use. Supply disjoint live input and output
buffers and a written-count pointer when needed. Initialization checks
that the context, arena, buffers and counter do not overlap and that each
I/O span is at most 16 MiB. For a generated
descriptor type `T`, `T_init(&memory, items, count, &value)` imports
native items, `T_length(value)` reads the length and `T_at(value, i)` reads
one element. Use `uint8_t` items for bytes and `uint32_t` scalars for
text. A borrowed view of a live descriptor has fields `arena`, `ticket`,
`start` and `count`. Use the same context in every call sharing storage.
The wrapper checks the arena, live ticket, layout, span and conflicts
between arguments. A guard during argument validation names the called
function at site zero. The generated length and element helpers also
reject reserved input tickets and whole-owner counts supplied in a
view. A parameter of owner type consumes its input. After
the final use of host-owned storage, including a returned owner, call
`graphc_release(&memory, value.ticket)`. Check `graphc_used(&memory)`
for outstanding storage. See the [C integration
test](../../tests/Integration/group_records_test.py).

A native caller is trusted to respect the generated types, canonical
inline data, region lifetime, input and output limits, and ownership
outside calls. Never reuse stale descriptors across `graphc_init`,
forge tickets, edit the runtime metadata or alias the region with I/O
buffers. Discard invocation state after a non-returning guard. Linking
native code into a trusted application gives it that application's
privileges. The authoring API continues to execute only checked graph
closures via the matching worker.

## Verification and compatibility

Static ownership checks run independently of tests and proofs. The
assertion policy protects earlier expressions and reachable helpers that
can influence a later memory-dependent check, including the loop
recurrence. Typed examples and sampled tests execute in the worker and
compare checked data. A postcondition sees the supplied arguments and
returned result. It cannot issue allocations or mutations.

Tests record `memory_bytes` and, on a complete worker reply, a `memory`
array in case order. Sample generator 3 covers collection interfaces.
It reserves disjoint sample positions for each argument's length and
payload, independent of the width of its in-process descriptor.
It hashes length, packed byte count and a `test-collection` digest for
each dynamic argument and result before constructing an aggregate
receipt. Tests compare complete canonical contents. Evidence replaces
a dynamic value larger than 4,096 packed bytes with its length, byte
count, digest and `omitted: true`. This keeps hex expansion out of the
graph value limit. Existing inline signatures keep generator 2.

The read-only proof model represents each root sequence by an immutable
array and a bounded length. Terms for views retain the symbolic source,
offset and count through calls and nested slices. Byte and scalar domains
and canonical inline elements are enforced at reads. A range uses
checked start and count. The model checks lengths, indices, slice guards
and the entire output span of `emit_bytes` on bytes, including any output
prefix. A small constant `each` can unroll up to 64 elements. For a
symbolic count use a loop invariant over the accumulator and checkpoint
index as for `fold`. The step gets the actual rebased element and index.
Contracts, comparison and exported SMT queries share this model.

For a read-only map or set, the current dense order is a prefix of
some ordering of all possible keys. Represent that prefix with a length,
an array of canonical entries and a map from key to position. Require
each observed entry's key to map back to its index and each queried
key's position to contain that key. A key is present exactly when its
position is below the length. This handles `get`, `get_or`, `contains`,
`at` and iteration without modeling implementation-specific hash probes.
It also checks the eagerly evaluated default in `get_or`.

The observed pairs form a partial bijection that can be completed in
either direction. The position bound uses the exact key cardinality
through 2³¹, including enums, variants and bounded sequences. For larger
domains, 2³¹ positions suffice for all possible live entries plus all
lookup observations in the bounded formula. No user operation reveals
an absent key's position. Enforce these constraints in both precondition
and violation checks. When exporting a small, concrete counterexample,
complete every entry and check its inverse before returning any keys.

Read-only proofs assume valid storage on entry. They cover accesses
after a successful import. The transport limits and space required to
materialize a particular witness are separate checks.

### Local allocation proofs

A contract on a call-free function with inline arguments and result
can also reason about local vectors, byte buffers and growable strings.
Start with an empty arena of arbitrary size from 0 to 134,217,728 bytes.
Use `["memory_limit"]` in `requires` or `ensures`. An `ensures` may read
`["memory_used"]` and `["memory_peak"]` after all normal cleanup.
For example, the following entry returns whether there was room for
one byte, including its descriptor.

```json
["try_alloc", ["alloc", "bytes", 0],
  ["mut", ["local", 0], ["try_push", ["local", 0], 65]],
  false]
```

The postcondition below must hold for every budget, including 48 bytes,
which permits an empty allocation but no append.

```json
["and", ["eq", ["result"], ["ge", ["memory_limit"], 49]],
  ["eq", ["memory_used"], 0]]
```

Bind `alloc` directly with `let` or `try_alloc`. The model tracks
reservation, geometric growth, explicit and implicit releases, current
usage and peak usage on each live path. It checks `push`, `extend`,
`put`, `reserve`, `clear`, their fallible variants and reads through
loans. A bulk append snapshots the source interval, including previous
writes. Resolving a read uses the latest covering write. No unrolling
by the number of copied bytes is needed. The formula budget also bounds
the number of expanded writes. The exported SMT uses the same guarded
array operations and budget constraints as the built-in verifier.

Evidence, `graph.smt` and the corresponding version 1 SMT manifest row
label this scope with the optional field `memory_scope: "fresh_arena"`.
The C++ `SMTObligation` exposes `freshArena`. Such a theorem cannot
serve as a callee assumption or certify a stateful rewrite. A caller
may already have reservations. The verifier checks the scope on each
established guarantee. A changed implementation can preserve the
caller's proof when its rechecked guarantee and scope are unchanged.
SMT export checks the typed memory operations in the callee directly
because it does not establish the guarantee.

In `unsigned-lex-v3` witness selection,
minimize the modeled budget first, then input length, arguments including
sequence lengths, input bytes, each sequence's contents and the proof
index when present. A budget counterexample reports `memory_bytes` for
replay. A noncanonical witness is not reusable evidence.

Unsupported cases include table allocation or mutation, sorting, owned
returns, bulk UTF-8 encoding, transfer of local owners and inductive
checkpoints with mutable storage. Use typed tests and the runtime guards
for these. An unsupported operation cannot be certified through a
summary or reused as an unchanged pure helper.

### Compatibility

Semantics version 13 retains GCV, GCS, SQLite schema 7 and public JSON
protocol 2. Existing bounded collections retain their original semantics.
Rebuild worker and client together. Refresh type, module, MLIR, IR,
object, contract, comparison, SMT and test query identities (revisions
7, 4, 5, 5, 4, 8, 2, 7 and 8 respectively). Include ownership analysis,
storage formats, the memory model and proof translation in the relevant
source stamps. The worker stamp covers the arena and transfer validator.
Execution evidence depends on the worker identity and allocation budget.
Changing only the budget can rerun affected tests while retaining
compiled objects. A warm cache validation counts as reuse.
