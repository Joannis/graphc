# RFC 0056 — Static UTF-8 output

## Problem

A function that emits an HTML document should be able to keep its
fixed markup with the program. The inline ABI flattens nested arrays
and records into at most 64 lanes. A string also reserves one length
lane. Nesting does not lift that limit. Passing a template as runtime
input places an obligation on every caller.

## Expression and identity

Semantics 15 adds `["emit_text","literal"]`. This function-body
expression requires the `output` effect. Its result is the number of
UTF-8 **bytes** written, typed `i64`. Preserve embedded zeros and
normalization distinctions. There is no implicit terminator, escaping,
interpolation or newline. An empty literal returns zero. The expression
uses neither the input snapshot nor the graph arena.

The text is an opaque string attribute at one source position. A string
starting with `$` is still data in a named batch. Existing canonical graph
validation checks UTF-8. Limit all such literals in one function to 1 MiB
before lowering. The existing message and graph limits still apply. The
literal participates in the ordinary function revision and typed tree.
Identical bytes in a function can share compiled storage. Extracting a
fragment preserves its output effect. Changing any byte invalidates the
reader's code, direct evidence and dependent executions even when the
literal length is unchanged. Storage congruence requires identical bytes.

## Execution

Materialize private constant data in the MLIR LLVM dialect. Check the
current cursor against capacity and compare the entire byte count with
the remaining space before computing the destination or writing. Copy
unaligned words and the final zero to seven bytes on the successful path
only. Advance the shared cursor once. Failure uses `output_limit` at the
source occurrence and retains the worker's existing all-or-nothing reply
semantics. No new runtime symbol, host service, arena allocation, object
ABI, worker protocol or storage schema is required.

## Verification and resource bounds

Represent the literal by an immutable output segment. Keep branch guards,
call-relative offsets, capacity checks and the shared cursor from
[RFC 0023](0023-output.md). Length-only formulas do not construct per-byte
terms. Resolve concrete offsets directly. For a symbolic position, charge
a balanced byte selection against the existing formula budget. Over-budget
claims are unsupported. Concrete witnesses use the same bytes and existing
diagnostic size limits. The SMT exporter uses the same translation.

The [invocation model](0055-composable-bounds.md) charges one typed
expression and the exact literal size in `output_bytes`. Repetition and
branch rules apply unchanged. Static program data is separate from arena
storage. The graph step count gives no hardware copy-time guarantee.

## Versions and validation

The typed encoding stores the text in the attribute field. Advance the
type and module queries to 9 and 6, MLIR materialization to 7, contract
and SMT queries to 12 and 11, equivalence to 5, tests to 10 and profile
and bound queries to 2. Source stamps also cover dependent queries.
The package format records the minimum applicable semantics. Preserve
semantics 14 and all original bytes for existing artifacts. A bundle
containing a writer with `emit_text` requires 15. Independently rederive
the version from member bodies when inspecting a bundle or installation.
The receipt uses the maximum over its selected packages. Reject a
noncanonical claim in either direction.

[Output tests](../../tests/Verification/Output.cpp) exercise exact UTF-8
including NUL, a symbolic index, solver replay, template edits, a 1 MiB
literal, output overflow and both optimization levels. The
[MCP test](../../tests/Integration/output.py) checks the
[HTML example](../../examples/html.json), paging, extraction, deduplication
and cross-target emission. [Package tests](../../tests/Unit/PackageTest.cpp)
cover old and new artifacts and attempted version downgrades.
