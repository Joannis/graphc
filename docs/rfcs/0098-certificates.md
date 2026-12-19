# RFC 0098 — Portable proof certificates for executable contracts

## Decision

A solver result or a script for repeating a search is insufficient for an
independent consumer. Add a proof-producing query and a separate, deterministic
checker for a discrete subset of [RFC 0006](0006-contracts.md). The existing
verifier, policy and graph store retain their authority. Checking a file does
not mutate a snapshot or import a trusted cache result.

```sh
graphc certificate DB CONTRACT NEW_FILE
graph-proof FILE --expect TRUSTED_THEOREM_DIGEST
```

Obtain the expected pin independently, for example from `graph.certificate`
with `request.mode = "pin"` in the consumer's reviewed graph. A digest sent
by the proof provider alone cannot identify the intended statement. Reuse
of a contract statement across implementations is distinct from certification
of a particular executable closure.

## Identity and evidence

The `portable_theorem` query reads a plain contract, its function and all
transitive contracts, functions, resolved type layouts and constants.
`graphc.theorem/1` contains those four UUID maps plus `root`, `format` and
the GraphC semantics version. Keys are canonical UUIDs. The pin is GraphC's
domain-separated hash of the canonical value encoding under
`portable-theorem`. The usual `statement` digest covers the root subject
and formula. A body edit changes the theorem pin even when the statement
and its consumers remain unchanged. Editing an unrelated function or the
display name of the subject has no effect on the theorem.

The producer compares each detached, retyped function against the graph's
`type_check` artifact. The checker uses the same expression type rules with
a closed set of bindings. It checks all references and call signatures,
disallows cycles and additional unreachable bindings, and requires complete
coverage of direct callee contracts. It never trusts a deserialized typed
expression supplied by the proof author.

`derive_certificate` requires the existing `verify_contract` query to have
succeeded. A proof is then constructed and independently checked before it
is returned. `certificate` exposes a summary, a small inline export or just
the pin. `check_certificate` compares a supplied proof against the live
theorem pin. Both checking paths perform zero solver searches. A matching
cached verdict is reported as reuse. A failed, unsupported or inconclusive
derivation issues no certificate and cannot weaken verification policy.
The standalone executable and `GraphC::Certificates` exclude the proof
producer, target compiler, execution worker and Z3 verification library.

## Distribution

Install with `cmake --install build/dev --component Certificates --prefix DIR`.
The [C++ package](../../README.md#install-only-the-proof-checker) separates
the checker, JSON wire codec, graph values and type checker from the compiler
and proof producer. It uses GraphC's ordinary LLVM, SQLite and threads
dependencies. A consumer requesting only `COMPONENTS Certificates` has no
GraphC dependency on MLIR, Z3 or the signing library. The checker opens no
store and requires no execution grant. The
[relocation test](../../tests/Integration/certificate_install.py) removes
the producer's store and rebuilds the checker as an external consumer.

## Calculus

The portable JSON object contains `format: "graphc.certificate/1"`, the
`theorem` value and a `proofs` map with exactly one proof per contract. Its
content digest uses the domain `portable-certificate`. A proof contains
two arrays, `nodes` and `rules`. References 0 and 1 denote false and true.
References from 2 through V+1 denote the V independent Boolean inputs.
The checker reconstructs the bit-vector circuit and the variable order.
Scalar lanes are listed in argument order with canonical structural field
order. Interleave them least-significant bit first, skipping exhausted
lanes. A universally quantified proof index adds a final 64-bit lane.

Each subsequent node `[v, low, high]` selects high when variable v is true.
Children must already exist, must differ, and must test strictly later
variables or be terminals. Equal triples are forbidden. This reduced ordered
decision diagram has a unique representation for each Boolean function.
The checker rejects ungrounded auxiliary nodes.

Each rule `[c, t, f, z]` establishes `if c then t else f = z`. Constant
conditions, equal branches and identity selection are built in. Other
rules split on the earliest variable in c, t and f. Both restrictions
must reduce by a built-in identity or a previously established rule.
Equal results demand exactly that result as z. Distinct results demand
the precise ordered node over those two children. Forward references to
proof steps, repeated or unused rules and inconsistent reductions fail.
The checker looks up identities and checks both cofactors locally. It
performs no Boolean search and cannot repair a missing derivation.

For every claim, require a nonempty domain and an identically false
violation function. A violation is any canonical input with an undefined
precondition, or a permitted input where execution fails, the postcondition
is undefined or it is false. Branches and active loop steps guard the
corresponding obligations. Boolean operators evaluate both operands.
Each direct call must meet at least one of its applicable preconditions.
The actual function is expanded and every assumed contract has its own
complete proof. No abstract callee result is granted as an axiom.

## Scope and trust

The first calculus models Booleans, fixed-width integers, signed and
unsigned arithmetic, masking shifts, casts, guarded division, bounded
folds, fixed arrays, records, enumerations, results and nonrecursive
variants. [Revision 2](0106-tree-certificates.md) also handles bounded
recursive values. Inactive payloads must be canonical. Floats, recursive
calls, dynamic storage, I/O, tasks, native calls, inductive annotations and
special theorem kinds are outside this version. Traces about temporal
progress or storage behavior are separate evidence. A proof here does
not certify machine-code lowering, the host environment or an adapter.

Limits include 32 claims and functions, 16 call levels, a 512 KiB
theorem, 512 input bits per claim, 65,536 decisions including terminals,
100,000 rules per claim and 750,000 encoded table items overall. Additional
expression and Boolean work limits bound elaboration. Some operations
such as wide variable multiplication can require exponential tables.
Exhausting a construction limit yields `unknown`, never an abbreviated
proof. The local file reader permits at most 16 MiB and one million JSON
values. RPC frames retain their previous 1 MiB and 100,000-value limits.
Large exports use the CLI and an exclusive output file.

The trusted base includes the agreed semantics and pin, canonical codec,
type checker, bit-vector circuit and small decision checker. The checker
does not trust the original solver, producer, database, cache or any
response status. The tests include altered tables, stale bodies, a
genuinely pinned false proposition, arithmetic boundary checks independent
of a generator and a proof larger than 1 MiB checked in a directory
containing only that proof.
