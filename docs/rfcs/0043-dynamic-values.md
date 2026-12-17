# RFC 0043 — Dynamic collections, Unicode strings and numeric types

Semantics 11 extends [structural values](0016-structural-values.md). A
function can return a vector whose length depends on its inputs and can
build a string one Unicode scalar at a time. Declaring a capacity keeps
calls, loops, worker replies and proof witnesses finite. There are no
mutable aliases, graph-visible addresses or heap allocations in the graph
language. The [temperature example](../../examples/temperatures.json) maps
quarter-degree readings to floating-point degrees with a bounded fold.

## Descriptors and data

| Type descriptor | Data example | Frame words |
| --- | --- | --- |
| `"i8"`, `"i16"`, `"i32"`, `"i64"` | `-30` | One, sign extended |
| `"u8"`, `"u16"`, `"u32"`, `"u64"` | `255` | One, zero extended |
| `"f32"`, `"f64"` | `1.25` | One, IEEE binary32 in the low bits or binary64 |
| `{"vector":"u8","capacity":4}` | `[0,255]` | Five, including length |
| `{"string":4}` | `"a🌡"` | Five, including length |

A declared sequence capacity is an integer from 1 to 63. Runtime lengths
range from zero through capacity. The 64-word limit applies to a whole
value and separately to the complete parameter list. A vector of elements
with width `W` and capacity `N` occupies `1 + N * W` words. Sequences add
one level of nesting, subject to the existing depth limit of eight.
Elements can themselves be vectors, records, results or any other value.
A string element is an `i64` Unicode scalar in `0..0x10ffff` excluding
`0xd800..0xdfff`. Indices count scalars. UTF-8 byte lengths and grapheme
clusters play no role. Embedded NUL, noncharacters, combining marks and
a leading byte order mark are data. There is no Unicode normalization.

Word zero is the length. Element `i` starts at `1 + i * W`. The complete
inactive tail is zero, including any nested lengths, tags and payloads.
Check bounds before reading elements and validate only the active children.
Reject a frame with nonzero padding, invalid scalar values, noncanonical
integer extension or a malformed active child. `u64` occupies all 64 bits.
The high half of an `f32` word is zero. In either floating type, reject
nonfinite words and negative zero when decoding frames. Inputs and operations
normalize both signs of zero to positive zero. Canonical words make structural
equality exact, including within nested result variants.

## Expressions

As before, operations evaluate operands strictly from left to right with
the documented control flow of `if`, `assert`, `let` and `fold`. A guard
belongs to the operation after evaluation of all its operands. Even a
static capacity query evaluates the collection. Updating a sequence
produces a new value with the same type. Indices and counts are `i64`.

| Form | Result and checks |
| --- | --- |
| `["literal",T,data]` | Validate data against any type `T`, including an empty vector or a string. |
| `["vector",T,N,e...]` | Zero to `N` expressions of exactly type `T`. |
| `["string",N,e...]` | Zero to `N` code point expressions. Guard each scalar. |
| `["length",xs]` | Active length, or the declared length of a fixed array. |
| `["capacity",xs]` | Declared vector or string capacity. |
| `["at",xs,i]` | Active element at `i`. |
| `["put",xs,i,e]` | Replace the active element at `i` with `e`. |
| `["append",xs,e]` | Extend by one element if space remains. |
| `["concat",xs,ys]` | Two strings or two vectors of equal element type. Capacities may differ. The result uses the left capacity. |
| `["slice",xs,start,count]` | Copy `count` elements starting at `start`, retaining the original capacity. |
| `["cast",T,x]` | Explicit conversion between numeric types. |

`at` and `put` still work on fixed arrays. Both require `0 <= i < length`.
A slice requires `0 <= start <= length` and `0 <= count <= length - start`.
The empty slice at the end is valid. Invalid ranges fail with `bounds`.
`append` and `concat` check the combined length against the left capacity
and fail with `capacity`. String `put` and `append` check bounds or capacity
before checking `unicode`. An invalid typed literal or a statically oversized
constructor is a checking error. An invalid computed code point is a runtime
guard failure. To grow into a larger declared type, concatenate onto an
empty sequence of that capacity.

Lowering keeps values in SSA. A dynamic subscript selects a whole element
through bounded comparisons. Slicing and concatenation use conditional
shifts by powers of two over whole elements. They never use an input as a
memory address. For each of these two operations add
`(width - 1) * bit_width(capacity)` to the usual charge of `width` against
the 32,768 expression slots. Here `bit_width` counts the binary digits in a
positive integer. This covers the generated selection stages even if
optimization can later fold a particular shift.

### Arithmetic and conversion

Integer data must fit the declared type. No numeric operation implicitly
widens mismatched operands. `add`, `sub` and `mul` wrap modulo `2^bits`
for both signed and unsigned integers. Use signed or unsigned ordering,
division and remainder according to the type. Signed division truncates
toward zero, and the remainder has the dividend's sign or is zero.
Both `div` and `rem` fail with `division` for a zero divisor or the signed
minimum divided by minus one. Bitwise operations and `rem` require integers.
Shift counts have the operand type and use the low `log2(bits)` bits.
`ashr` propagates the high bit even for unsigned data. `lshr` inserts zeros.

Floating `add`, `sub`, `mul` and `div` round at each operation to the
declared precision, nearest with ties to even. Preserve subnormals.
No contraction or fast-math flags are allowed. A zero divisor fails with
`division`. A result that would be infinite or NaN fails with `numeric`.
Finite comparisons use numerical ordering. `eq` and `ne` require identical
types and compare canonical values exactly.

- Integer to integer takes the mathematical value modulo the target width
  and interprets the bits in the destination type.
- Conversion to a floating type rounds once from the source value. This
  includes integer-to-binary32 conversion, where an intermediate binary64
  rounding can change the result. Overflow fails with `numeric`.
- Float to integer truncates toward zero before testing the mathematical
  target range. For example, `-0.75` converts to `0` as `u8`. Out-of-range
  results fail with `numeric`. The compiler supplies safe operands to LLVM
  division and conversion instructions even on a failing guard path.

### Identity, references and merge

Use the [source occurrence rules](0042-expression-identities.md). Vector
operands start at path `/3`. String constructor and cast operands start at
`/2`. Types and capacities are attributes. Typed literal data remains one
atomic occurrence. Numeric scalar literals also have one source site
regardless of their checked representation.

Follow [layout references](0039-composite-layouts.md) through vector
elements and through type slots of `vector`, `literal` and `cast` in
function bodies. Derive and check the direct layout edges. Resolve batch
names only in UUID positions, never in the contents of a string. A change
of signedness can affect a caller even though every frame width stayed the
same. Include the resolved descriptor in the checked signature.

The array rule for unambiguous element insertions, deletions and moves also
applies to a vector constructor with unchanged type and capacity. Disallow
moves across operations with guards. For `add`, `sub` and `mul` consult the
checked types of the three pinned versions and of the assembled candidate
before accepting a move. Independent layout edits can change a wrapping
operation into a floating operation only in the candidate. A `guarded_move`
conflict identifies the operation by its expression ID and path in the
first failing view, checking the candidate first. Floating-point arithmetic
can fail. A string constructor also checks its
operands. Independent edits at fixed positions remain eligible for merging.

## JSON protocol 2 and canonical encoding

The CLI `protocol` and `graph.describe` `wire` fields are 2. MCP lifecycle
versions and the request envelope are unchanged. Use UTF-8 JSON with exact
integer tokens over `[-2^63, 2^64 - 1]`. Preserve integers in clients,
including unsigned 64-bit results. A token containing a decimal point or
exponent denotes a finite binary64 number, rounded to nearest, ties to even.
Reject malformed numbers, overflow and nonzero decimal values that round
all the way to binary64 zero. Emit a fraction or exponent on every floating
value, even `1.0`. Decode paired UTF-16 escapes by adding `0x10000` to
the combined ten-bit offsets. Reject unmatched surrogates and duplicate
keys after decoding.

Bare integer expressions infer `i64` up to its maximum and `u64` above it.
A bare floating expression infers `f64`. A floating destination such as an
argument, typed literal or test expectation accepts either numeric token
and rounds from its decoded value. An integer destination accepts only an
in-range integer token. Indices in the API, UUID positions and control
fields retain their own schemas. Use a typed literal for string data.
The string `"A"` and the enum label `"A"` are distinct through their types.

Extend [GCV1](0002-identities.md) with the header `GCV` followed by byte
`02` and two tags. Every other tag, bound, byte order and map rule is
unchanged. Use the new header if and only if either tag occurs anywhere
in the encoded value.

| Tag | Payload, big endian |
| --- | --- |
| 7 | Eight bytes of finite IEEE binary64, excluding negative zero |
| 8 | Eight bytes of an unsigned integer in `[2^63, 2^64 - 1]` |

For example, `1.0` encodes as `47 43 56 02 07 3f f0 00 00 00 00 00 00`.
An integer that fits the original signed range always uses tag 3. Reject
redundant unsigned words, redundant version 2 headers, extended tags under
version 1 and noncanonical floating words. Canonicalization at the JSON
boundary maps signed zero to positive zero. Preserve the integer or floating
kind in source data, even when both give the same typed result. Two source
literals that round to the same `f32` may have different revision hashes and
the same checked output.

This rule applies wherever previous RFCs used GCV1, including revision
and note blobs, expression subtree hashes, review inputs, query data and
evidence. Every value in the original domain keeps its exact bytes. Schema
7 marks the extended value domain in SQLite. Upgrade schema 6 by changing
`user_version` in a write transaction. No existing content, index or
history needs a rewrite. Older tools must reject the newer store. GCS1
and GCS2 retain their [outer framing](0011-portable-snapshot.md). Each
length-delimited graph frame carries its own GCV version. A reader without
GCV2 support rejects the first extended frame. Use matched tools when
importing an archive or sharing a signed cache.

## ABI, runtime guards and trust

Object ABI 6 keeps the direct convention for effect-free functions whose
parameters and result are all `i64` or `bool`. All other signatures use
the existing bounded frame convention. The compiler constructs canonical
frames after checking the exact signature. The worker protocol is 8 with
binary reply magic `47 43 52 08`. The parent checks every returned word
against its result type before exposing any value or output. The failure
table extends [guard sites](0022-guard-sites.md).

| Code | Name | Examples |
| --- | --- | --- |
| 8 | `capacity` | Append to a full vector, concatenation too large |
| 9 | `unicode` | Surrogate or out-of-range code point |
| 10 | `numeric` | Floating overflow, conversion outside an integer range |

The CLI and MCP server always run native graph code in the separate worker.
Failure discards the entire case batch and all captured output. The existing
limits on input and output bytes remain independent of Unicode strings.
The standalone command validates argument and result frames and uses the
same typed JSON notation.

C and C++ clients use `intN_t`, `uintN_t`, `float` and `double`. Generated
vector structs contain `uint64_t length` and `T items[N]`. String structs
use `uint32_t items[N]` for Unicode scalars. Zero-initialize the aggregate
before populating its active prefix, for example `T value = {0}` in C or
`T value{}` in C++. Generated input wrappers ignore inactive fields, clear
padding, check lengths, Unicode and finite floats, and normalize negative zero. Invalid
input calls the supplied nonreturning `graphc_fail` with entry UUID and
site zero. Callers remain responsible for valid memory, enum discriminants
and the existing byte-capability preconditions. Raw frame callers must
supply fully canonical slots.

Native hosts must use the default IEEE floating-point environment, including
round-to-nearest ties-to-even, gradual underflow and masked exceptions.
Even a function with only integers in its interface can perform floating
arithmetic in a callee. Do not enable fast math, flush-to-zero or denormals
as zero. Hosts that change rounding modes must restore the default for
the call. Wrappers do not modify the caller's floating-point environment.

## Verification and reuse

Symbolic inputs, assumed callee results and induction checkpoints must
satisfy the frame constraints. Sequences use a bounded length and a
fixed bit vector with zero padding, first word most significant. Whole
element shifts implement concatenation and slicing. Evaluate every operand
and record its guards even when the solver can simplify the resulting
selection. Apply comparisons, shifts, wrapping arithmetic and division to
the declared bit width. Finite floating values travel in canonical words.
Use SMT floating-point operations for arithmetic and conversion with the
same rounding directions and guard order as native execution.

Export `QF_BVFP` for floating formulas, or `ALL` when floating operations
and byte arrays are combined. Retain `QF_BV` and `QF_AUFBV` for formulas
without floating operations. Represent a conversion to IEEE bits in portable
SMT-LIB by a fresh bit vector constrained to decode to the floating result.
Only finite results are used after the guard. Counterexamples decode via
the same frame validation as worker replies. Within the 65,536-slot formula
budget, floating arithmetic and conversions additionally charge the greater
of the source and result bit widths. Timeouts, resource exhaustion and
unknown solver results remain inconclusive.

Generator 2 retains the `test-sample` hash stream `[1,seed,case,slot]` and
static offsets of old types. Sample valid lengths, active elements, both
sides of the surrogate gap, signed and unsigned boundaries, finite normal
numbers and subnormals. Compare expected unit and integration results
after flattening both sides at the declared type. Sampled predicates use
the same width, rounding and guard rules. Samples remain empirical evidence.

Bump the type, module, MLIR, LLVM IR, object, contract, SMT and test recipes
to revisions 5, 2, 3, 3, 2, 5, 4 and 6 respectively. Include guard mappings
in worker, compiler and evidence stamps. Typed results, worker replies and
observations are reusable only under the matching implementation stamps,
target, options and tracked dependencies. No cache hit counts as execution.
