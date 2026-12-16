# RFC 0016 — Structural values

Semantics 3 extends [scalar functions](0004-executable-semantics.md) and
[local bindings](0015-local-values-and-folds.md). A type is a closed value in a
signature or an expression. No resolution of external type nodes is required.
The whole-program validation index can still track only the function and
its direct callees' public signatures and effects. Introducing references to
type definitions will require new tracked dependencies and an index change.

## Types and data

| Type descriptor | Example data | Slots |
| --- | --- | --- |
| `"i64"` | `-42` | One signed word |
| `"bool"` | `true` | One word, 0 or 1 |
| `{"array":"i64","length":2}` | `[8,13]` | Concatenated elements |
| `{"record":{"count":"i64","empty":"bool"}}` | `{"count":2,"empty":false}` | Fields in ascending ASCII name order |
| `{"enum":["ready","busy"]}` | `"busy"` | Zero-based ordinal in declaration order |
| `{"ok":"i64","error":"bool"}` | `{"ok":21}` or `{"error":false}` | Success flag, success slots, error slots |

Compose these descriptors to depth eight. Arrays, records and enum declarations
have 1–64 members. Field names and distinct case names match
`[A-Za-z][A-Za-z0-9_]{0,62}`. The parameter list may have at most eight
parameters and 64 total slots. Each value may have up to 64 slots. Result values
always initialize the inactive arm to zero. A signed word carries its two's
complement bits. All values are immutable, with structural equality and no
observable addresses or aliases.

Each expression has the existing 4,096-operation and depth limits. Its types
may occupy at most 32,768 slots summed over source expressions. The checker
also limits expanded descriptors including distinct callee signatures to a
cost of 4 MiB. Charge 16 for a scalar, 48 for each composite, 8 plus the
byte length for each label and the cost of each child descriptor once.
The GCV and API size limits apply independently.

## Operations

Operands are expressions, except for literal data, type descriptors and field
names. Existing `eq`, `ne`, `let`, `if`, `fold`, assertions, parameters,
calls and returns accept structural values of exactly matching type.

| Form | Meaning |
| --- | --- |
| `["literal",type,data]` | Validate literal data. Never interpret a value as code. |
| `["array",a,b,...]` | Construct a fixed-length homogeneous array. |
| `["length",a]` | Evaluate the array, then return its static length as i64. |
| `["at",a,i]` | Read the zero-based i64 index or fail with `bounds`. |
| `["put",a,i,v]` | Evaluate all three operands in order, then check bounds and replace an element. |
| `["record",{"x":expr,"y":expr}]` | Evaluate fields once in ascending name order. |
| `["field",r,"x"]` | Select a statically known field. |
| `["with",r,"x",v]` | Return a record with one field replaced. |
| `["ok",errorType,v]` | Construct success, inferring the success type from v. |
| `["error",successType,v]` | Construct failure, inferring the error type from v. |
| `["is_ok",r]` | Test the tag. |
| `["unwrap",r]` or `["unwrap_error",r]` | Read the requested arm or fail with `variant` (guard code 5). |

Array indexing uses a bounded chain of selects. Graph expressions cannot
compute pointers. The only memory operations introduced for this ABI are
fixed offsets in compiler-generated host wrappers. A result containing an
error is an ordinary return. A failed guard ends the invocation. Use lazy
`if` to avoid evaluating an invalid arm.

## Lowering and boundaries

Target ABI 2 flattens signatures to i64 and i1 values. Calls return the
corresponding MLIR result list. The depth budget remains a separate first
argument. The public scalar adapter remains available for scalar signatures.
Any composite parameter or return selects
`void frame_graphc_fn_<uuidhex>(const int64_t *inputs, int64_t *outputs)`.
A trusted host must supply valid values, including enum discriminants and
zeroed inactive slots, with enough space for both frames. A raw pointer interface
cannot validate its caller's memory. Prefer the generated wrappers.

The manifest includes `c_params`, `c_result` and `c_function`. The C header
uses a canonical descriptor digest for each composite type name. Read array
members as `.items[i]`, record fields as `.f_<label>`, enum constants as
`<type>_<label>`, and result members as `.ok`, `.value` and `.error`.
Input wrappers ignore inactive result fields. C callers must provide valid
enum values. The standalone command takes one JSON argument per parameter.
Quote arrays and objects for the shell. Its small type-directed reader rejects
extra, missing or repeated fields, invalid tags, overflow and incorrect lengths.
The compiler generates descriptors from bounded identifier labels and fixed
types. It never includes free-form source text from graph data.

Worker transport 3 sends canonical word arrays and input and output widths
with the selected entry convention. Both sides check widths and case counts.
The worker uses fixed-capacity frames for each invocation. Output frames are
decoded and validated by the supervisor. The response cap is 256 KiB for
up to 256 cases. Changing a worker implementation stamp or target ABI changes
the corresponding cache keys.

## Verification

The solver packs a composite into a bit vector in frame order, first word
most significant. Scalar Booleans remain logical terms. Every free input and
abstract call result has explicit well-formedness constraints for Boolean
words, enum ranges and inactive result fields. Without these constraints
counterexamples can be impossible to execute. The minimizer orders composite
words lexicographically by unsigned bits. A full input can require up to
4,096 bit probes plus the initial smaller-tuple query. Existing timeouts
and non-reuse of noncanonical witnesses still apply.

The solver and property interpreter charge a budget of 65,536 slots per
expanded expression evaluation. Symbolic dynamic indexing also charges the
width of the indexed value. Solver exhaustion never establishes a proof.
The sample generator addresses each scalar by its static slot offset.
Result tags select one populated arm. Enum samples use a case index modulo
the number of labels. Existing scalar sample sequences remain unchanged.

[Reading a sensor slot](../../examples/reading.json) demonstrates a verified
result returning one value or a specific error. A contract covers all possible
index and record values. Its unit tests cover two examples.
