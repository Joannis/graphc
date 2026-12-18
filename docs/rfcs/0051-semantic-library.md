# RFC 0051 — Semantic library discovery and pinned composition

## Decision

Represent a library operation with five independently revisioned records in
the [semantic graph](../architecture.md). Keep execution in the existing worker
and verification in the existing query engine. The authoring API produces
candidate transactions. A launcher decides what may be committed, which
artifacts to trust and which host services may be used.

A capability key is a retrieval handle. Sharing a key, a release version,
a description or some vocabulary does not establish interchangeability.
Only a typed, checked obligation can supply a formal guarantee. See the
[agent guide](../semantic-library.md) for executable requests.

## Records and identity

Each record has an ordinary graph UUID and a canonical GCV revision. Reserve
the following format families. Reject unknown versions and extra fields in
the record schemas. Derive and check graph edges from payloads as for
functions, contracts and export modules.

| Format | Graph kind | Content and dependencies |
| --- | --- | --- |
| `graphc.capability/1` | Interface | Key, version, short description and search terms |
| `graphc.specification/1` | Interface | Capability, version, expanded typed signature, `requires`, `ensures` and property names |
| `graphc.implementation/1` | Operation | Version, strategy, executable function and links to the four other records |
| `graphc.applicability/1` | Effect | Target families, required features, numeric model, constraints, estimates, limitations and optional provider boundary |
| `graphc.evidence/1` | Environment | Subject, ordinary test and contract UUIDs and optional proposed laws to challenge |
| `graphc.resolution/1` | Environment | Entry, body revision, request, exact target, policy, wrapper proof pin and ordered selected steps |

The standard builder derives a capability UUID from its key, a specification
UUID from the key, variant and expanded signature, and per-implementation
records from the subject UUID. Independent versions and content histories
allow several functions to share a theorem shape. A revision of a function
can change the resolved implementation without changing any declaration.
The two hexadecimal decoder releases illustrate a new implementation version
with identical public specification and contract pins.

Resolve a binding only when the subject signature agrees with the
specification and referenced obligations concern that same subject.
Every binding needs test coverage. A non-null postcondition also needs
a matching ordinary contract. A declaration references the obligation.
Its status is determined by the verifier for the selected snapshot and
environment. A null postcondition denotes the absence of a formal claim.
The input predicate can still describe restrictions such as a file
offset and maximum read size. Proving a domain inclusion alone never
establishes totality or a postcondition.
Descriptions, property names and strategy estimates have no proof authority.

The record families reuse existing graph kinds, edge kinds, UUID and digest
encodings and SQLite storage. They add no execution opcode, language ABI or
alternate evidence store. Specification authority covers creation and edits
of these records. An implementation-only edit can still change a function
body subject to the existing assertion and publication checks.

## Package and component boundary

Use [RFC 0049](0049-versioned-packages.md) with `graphc.bundle/2` for
packages containing semantic records. Ordinary libraries without them keep
`graphc.bundle/1`. Decoder and packer agree on this distinction. Preserve
each library's closed binding set, module, dependency pins, artifact digest
and local verification. Application resolutions do not ship inside library
packages. A standalone component includes a selected wrapper's resolution
and the reachable bindings it needs.

Rebuild the nine original 1.x releases with their exact bytes and retain
them alongside the new 2.x packages. A new public theorem changes the
export descriptor pinned by callers. Preserve the existing package update
rule requiring equality of the original descriptors. The semantic
`std.encoding` 2.0.0 and 2.1.0 releases change the same decoder as
[the original upgrade](0050-standard-library.md). They exercise the
existing checks on the packaged JSON Lines application.

A semantic package can import a contract as a premise for a direct call.
Record the contract UUID and digest of the complete public export, including
the guarantee revision. Verify the premise using the installed dependency.
Only a contract edge to a published guarantee is eligible for this exception.
Legacy bundles retain the original call-only import rules. The `std.time`
contracts on durations and timestamps exercise this mechanism through
`std.math`.

Only direct public functions may be selected from installed packages.
A consumer contract may depend on a contract explicitly pinned by a direct
export. A resolution can refer to an implementation of that export. A
local specification or implementation can refer to its public semantic
declarations. Private functions, unexported obligations and transitive
packages remain outside these exceptions. No semantic request can change a
package pin, choose a source or grant access to a provider.

## Deterministic discovery

A session may index the last validated immutable commit. Match both the
commit number and snapshot digest. A committed metadata change receives
a new number even if semantic content is identical. Rebuild the index for
every mutable draft. Keep all records and their backing snapshot together
so an index cannot point at a newer function with the same UUID.

Use lexical terms to rank likely capabilities. A description-only query
runs no compiler, worker or solver query. Structural unification binds
variables consistently across parameters, array lengths and results.
The current generics range over existing monomorphizations, including
integer order, ownership, copy and bounded integer parameters. No inference
can fabricate a new verified type instance.

Hard constraints apply before ranking. A textual hint alone cannot
authorize selection. Check direct visibility, types,
target, required features, numeric representation, inferred effects, grants,
resource bounds and required evidence. The target model uses the compiler's
fixed CPU baselines. Unsupported features stay unresolved. No untrusted
request changes the LLVM target machine configuration. Numeric width is
distinct from significand precision. A floating-point implementation needs
separate error evidence before any accuracy bound can be used.

An unknown cost cannot meet a mandatory maximum. A preference can use the
number of static graph operations as a latency proxy. The static count says
nothing about actual loop trip counts, elapsed time or energy. Tie breaking
uses stable implementation UUIDs. Selection returns the reason and the
scope of each check. An unsatisfied request yields no selected implementation.

## Subsumption

Use the ordinary proof query to establish the candidate contract. For
pure inline signatures build one symbolic frame of arbitrary well-formed
arguments and one independent well-formed result. Check totality and
nonemptiness of the requested domain. Check that the requested precondition
implies the candidate's precondition. Over their shared domain, conjoin
the established candidate postcondition and seek a violation of the requested
postcondition, including any failed guard. This quantifies over all values
allowed by the contract, independently of the algorithm.

A partial domain overlap with sufficient guarantees is conditional.
Disjoint domains and countermodels to required postcondition implication
are incompatible. A countermodel to implication need not be an executable
counterexample to a particular implementation. Ill-typed, overlarge or
unsupported predicates and inconclusive solver results never count as a
match. Keep solver uncertainty non-reusable. Outside this fragment, allow
exact agreement, elimination of positive conjuncts and monotone literal
lower bounds on the fresh arena budget. Preserve the entry-only scope.
Project checked expression trees and normalize only matching Boolean
and i64 literals to their scalar lanes. For restrictions without result
guarantees, the verifier uses only argument values and immutable lengths.
No symbolic result or provider behavior is needed in this case.

Translate named properties to checked predicate syntax before proving
implication. For three-element arrays enumerate all six permutations.
A stable permutation requires strictly increasing keys across adjacent
inversions of source positions. With sorted keys this prevents the reversal
of equal-key runs. Tagged records make relative order observable. Untagged
equal values are indistinguishable, so also require a declared stable
variant for an explicit stability request. A replacement has to preserve
the reference variant as well as its formula. Check additional consumer
requirements in the reference domain unless the consumer supplies a
different one. A domain restriction cannot waive an evidence requirement.

## Effects, resources and trust

[RFC 0055](0055-composable-bounds.md) extends these resource checks to
whole programs. It also permits explicit expansion of a closed memory
body in a caller proof while retaining the restriction on summaries.

The typed function closure provides a conservative may-effect set. Track
actual operation sites separately from the set of allowable effects.
A site can be conditional. Neither a site nor a permission records a live
call. The ordinary execution recording identifies the actual call sequence.
A provider can perform additional work outside GraphC. External eligibility
requires explicit trust in the provider's stated behavior and a choice of
live or replay mode. Live selection also requires compatible launcher grants.
A replay-only resolution cannot be run live. Provider commands and credentials
never enter a semantic record.

For the initial external adapter use [RFC 0044](0044-external-calls.md),
`graphc.provider/1`, an interface version, value ownership, typed permissions,
declared effects and explicit assumptions. The host-selected provider can
wrap code from another language or a platform service. Verifying replay
checks only deterministic graph behavior for the recording.

[RFC 0060](0060-native-package-bindings.md) adds the `native` execution
mode and `graphc.native/1` as a second trust boundary. It extends effect
profiles, resource lifetime checks and binding fingerprints. Native
selection leaves the operator's link step as an explicit obligation.

A static zero arena bound requires the absence of allocations and growth
throughout the closure, no external service and no imported collection
storage. Exclude worker process startup, LLVM and supervisor allocations.
A positive fresh-arena upper bound must be an unconditional top-level
conjunct of a proven contract on `memory_peak`. Keep its domain and scope.
Reject that bound as a step summary during composition or replay, including
when the request asks only for memory analysis or a resource maximum.
Report test memory samples and empirical quantiles separately. They do
not establish a bound. Unknown stack, energy and device characteristics
remain unknown. CPU object emission evidence covers an exact target and
artifact set. It cannot validate execution on foreign hardware.

## Composition and replay

Try eligible direct implementations and concrete specializations before a
bounded breadth-first search of unary continuations. Check the first
function's complete argument list. A link may copy a value, move an owner
once or loan it immutably. Keep evaluation ordered with nested `let`
bindings. Do not invent shared mutable loans, parallel calls, conversions
or implicit providers. Merge external interfaces only on exact agreement.
Apply allowed effects to each step and required operation sites to the path.
The search limit is eight stages, 512 partial paths, 8192 candidate
connections and 16 complete candidate checks. Index unary continuations
by their value and loan types. Memoize stage and connection checks during
a request. Reject repeated implementations along one path. Reaching a
limit produces an obligation, never a proof of absence.

For a nontrivial edge, rebind the successor's unary precondition to the
predecessor's result and check implication under the predecessor's domain.
For an end-to-end law, attach a new contract to the wrapper, using all
relevant direct call summaries. The existing verifier must prove it, including
call-site preconditions, guard order and the full result. A fresh-arena proof
cannot establish a summary at an arbitrary call site. For structural plans
without a global theorem, report outstanding behavior, resource and external
assumptions explicitly. Worker tests on an optional fixture remain empirical.
Type check the proposed wrapper on a disposable graph fork. A plan returns
ordinary graph edits and grants no staging or commit authority.

When a structural request leaves the input domain unspecified, an initial
operation may require an extra restriction. Prefer a compatible complete
path. If none is found, the planner can offer a conditional path with the
restriction as an obligation and in the pinned inputs. Never narrow an
explicit input domain, assume an internal link or remove a mandatory law.
The execution budget must meet any selected arena assumption.

A resolution pins the wrapper body, normalized inputs, ordered implementation
and subject UUIDs, binding fingerprints, selected evidence keys and artifacts,
optional target object digests, exact target identity and launch policy.
The resolution UUID derives from the entry. Regenerate the wrapper from the
chosen steps and reject inconsistent signatures, bodies and wiring. Validate
the relevant reachable manifests before compilation, verification, publication
and execution. Re-evaluate the exact selected steps against the normalized
request using the same eligibility checker as discovery. Rebuild the
premise and test pin sets, the wrapper theorem and its proof identity.
A pinned replay never searches for a better strategy. Explicit
reselection produces a new plan for review. Old commits retain their original
bindings. Compiler results associate MLIR, LLVM IR and objects with resolution
and specification references outside the generated executable.

Object set and static library directories with resolutions use header
format 3 in `manifest.jsonl`. Carry compact provenance for lowered units
and a `resolution_file` pointing to `resolutions.jsonl`. Each line contains
the original graph UUID, revision and manifest payload accepted for replay.
The object-set digest continues to identify the target and object bytes.
Builds without selections keep their existing format 1 or 2 headers.

## Incremental queries

Use the normal source-stamped, traced query definitions. All five new query
families start at revision 1. No global standard library epoch is read.

| Query | Reads and validity |
| --- | --- |
| `library_profile` | Typed function and callee closure, effects, numeric formats and structural resource facts |
| `library_resource` | Typed statement and successful fresh-arena proof for a peak bound |
| `contract_implication` | Specification revision, requested predicates and solver environment |
| `library_binding` | Chosen strategy, capability key and version, specification, applicability, resolved function and profile |
| `library_resolution` | Resolution, target, selected implementation fingerprints and specification references |

Check evidence pins separately using the ordinary verification queries. A
test edit invalidates its evidence. A different implementation with the
same reestablished theorem can leave caller proofs reusable, while dependent
objects and observations follow their normal traces. Adding an unrelated
capability cannot change a selected binding or require reoptimization.
Comparisons inspect prior commitments and evidence through ordinary snapshots.

Use deterministic contract UUIDs on private forks to check proposed laws.
A refuted claim and its concrete witness are addressable through the
ordinary contract cache, including after process restart. A changed subject
or verifier invalidates that evidence. Cache eviction may require recomputation.
Reuse the registered callee premises and loop invariant when challenging
a different postcondition. The verifier checks the entire proof context
against the proposed domain. An abstract countermodel stays unknown and
cannot support a proposal to retain a concrete failure.

An agent can retain a refuted law for later discovery through a local
`graphc.evidence/1` record. Its UUID derives from the exact subject and
typed statement. Reserve an empty obligation list for such a record and
require exactly one challenge. Limit a subject to eight local records in
addition to the package's challenges. Store no verdict, cached witness or
authority in the graph. Index the record by subject and UUID. Re-evaluate
the law through the ordinary query every time it is requested. A previous
failure may now be a success. The proposal requires explicit staging with
specification authority. It changes neither the package nor a selected
implementation's fingerprint.

Repeated typed program templates can suggest a generalization of differing
integer literals. Such suggestions never certify equivalence. Registration
requires a checked contract, passing unit evidence, the applicable publication
policy and an authorized graph transaction. Replacing a strategy additionally
checks contract preservation. No autonomous publication occurs.
