# RFC 0093 — Validation from the semantic graph through LLVM IR

Status: implemented.

`validate_translation` compares the checked GraphC call graph with the
actual target-specific `llvm_ir` artifacts of its implementation closure.
An optional replacement root must have the same signature. The verifier
uses the existing GraphC symbolic evaluator on one side and a separate
interpreter of verified LLVM modules on the other. The agent cannot submit
raw LLVM. A typed optional precondition must be defined and inhabited.

Start with canonical input words. Interpret the public worker entry and its
calls, including scalar conversions, disjoint bounded input/output frames,
constant word offsets, flat aggregate returns, branches, simultaneous phis,
selects and direct calls. Query revision 2 also supports zero-initialized
and partially constant flat structures. A poison lane remains undefined
until it is overwritten. Extracting it or returning an incomplete structure
cannot discharge the validation. Reverse postorder merges disjoint paths. Backedges
start a new round. A path reaching the expansion bound must be proven
unreachable. Treat the runtime failure callback as terminating. Compare
return versus failure, guard reason and every returned bit. Diagnostic node
and site labels, resource use and timing are outside this equivalence.

The supported fragment covers inline pure acyclic functions, integer
arithmetic and strict binary32/64 arithmetic. Use round-to-nearest ties to
even, explicit guards and unconstrained IEEE NaN encodings. Possible
undefined arithmetic or a discrepancy that depends on a NaN payload
leaves an unresolved input. Reject unmodeled instructions, metadata,
optimization flags, pointer operations and reads of undefined members.
Check control disagreement before result disagreement. An optional
overapproximation replaces division on both sides by the same uninterpreted
function per opcode and precision. Only an unsatisfiable disagreement is
conclusive. A counterexample must satisfy the exact encoding.

The agent operation accepts the same optional target triple as compilation
and cache inspection. It checks the source and candidate's resolution
manifests for that target before retrieving the IR proof. The separate
`resolutions` field reports the current admissibility checks, which may
change independently of the IR. An existing IR proof alone cannot grant
permission to select an implementation.

The query records source and implementation closures, module artifact
digests, target and solver identity. It makes no claim about later machine
optimization, object emission, linking or the worker environment. The
mutation tests inject erroneous IR only through a test query definition,
without executing it. Budget exhaustion never yields a certificate of
equivalence.
