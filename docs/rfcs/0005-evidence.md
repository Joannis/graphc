# RFC 0005 — Attached tests, policies and evidence

A unit test has kind `test`, an independent UUID, the exact semantic fields `subject`,
`args` and `expected`, and one implementation edge to the subject. It observes one
pure function invocation. A reverse lookup discovers the test without changing the
function. Inputs and the expected value must match the subject's signature.

The `run_test` query checks the test revision and subject signature, then records the
actual transitive call graph, implementation reads and object-producing queries while
assembling the worker request. Its environment contains the target and compilation
settings, expected worker implementation stamp, runtime protocol, depth and
resource configuration. Paths do not identify a worker. Prior evidence under the
same expected implementation remains valid without launching a worker. On a miss
the compiler and worker check each other's implementation stamp before accepting
a new observation. Both executables must come from a trusted installation.

Evidence is stored in the same immutable output blobs and query history as other
results. The `verification` key hashes the concatenated lowercase hex query identity
and input-trace digest. The output digest addresses the canonical observation. The
identity and trace, together with the recorded key, distinguish evidence for different
assumptions even when observations are byte-identical.

A passing test is empirical. A wrong result or deterministic execution guard is a
failure. Timeouts and worker or compiler errors cannot establish a pass and are
non-reusable. Uncontrolled effects are rejected by the initial type system. There are
no unrecorded fixtures, random generators or file reads in the unit-test model.

The `default` policy requires valid function types and effects and success of all
attached obligations. `tested` additionally requires at least one unit test on every
function. Both fail closed for unsupported obligations. The status field of a graph
node can never serve as verification evidence. A policy check on its own does not
grant permission to publish a change.

Implementation access may add functions and tests and edit a function body. Changing
or removing existing test, contract or proof revisions, changing a function signature
or its effects, and removing nodes require specification access. Trusted tools must
apply `authorize` at mutation and publication boundaries. The lower-level C++ graph
store and local SQLite owner are part of the trusted computing base. Checksums cannot
authenticate an untrusted database.

Statistics count type/effect and formal queries as verification executions. Test
and compilation callbacks are counted separately. JIT links count completed links
observed through successful calls and runtime guard failures. Traversing the snapshot,
resolving policy requirements and validating cached inputs still incur work.

Existing inline assertions are protected at edit and publication. Compare the encoded
predicate, operand path and surrounding conditional or assertion guards. A changed
predicate, moved guard or modified branch condition requires specification authority.
The semantic diff reports added and retired guard counts and flags possible weakening.
An edit to the guarded value can preserve the original guard. This is a conservative
syntactic test. [RFC 0041](0041-assertion-helpers.md) adds protection for
implementations used by predicates and enclosing control expressions.
Reachability still requires independent obligations.
