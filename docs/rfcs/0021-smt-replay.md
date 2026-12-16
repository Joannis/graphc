# 0021 — Portable contract checks

Accepted. The `smt` query, `graph.smt` operation and CLI bundle export are
additive. The graph and verification record formats remain unchanged.

## Semantics

GraphC's verifier and exporter use the same checked implementation, specifications,
symbolic execution, call-site assumptions and safety predicates. Each contract
gives rise to two [SMT-LIB 2](https://smt-lib.org/language.shtml) scripts. The
[logics](https://smt-lib.org/logics.shtml) are QF_BV and, with either byte
capability, QF_AUFBV.

| Script | Required answer | Meaning |
| --- | --- | --- |
| `domain` | `sat` | At least one well-formed input allows safe evaluation of a true precondition. |
| `violation` | `unsat` | No input violates precondition safety, evaluation safety, a callee precondition or the required postcondition under the given assumptions. |

Check the domain even if the violation query returns unsat. Otherwise an
impossible precondition could discharge any claim. A caller formula can remain
unsat when its callee fails to establish an assumption. Require all answers
in dependency order. A sat violation containing abstract calls or
[loop checkpoints](0026-loop-invariants.md) can describe
an unreachable result. It need not be a concrete executable counterexample.
Timeout, unknown, parse errors and missing checks cannot establish the claim.

The two scripts can be run in independent solver processes. This tests solver
agreement on a particular translation. The compiler's graph interpretation,
symbolic translation and emitter remain trusted. The scripts provide no
independently checkable proof certificate. Rendering or replaying a script
cannot mark a GraphC obligation proven.

## Determinism and reuse

Generate variable names from fixed argument and call ordinals and the two
input symbols. Visit the quantifier-free term DAG in operand order and assign
one definition per shared compound term in postorder. The printer explicitly
maps the supported operators and rejects unrecognized syntax. In a local
experiment one extra unused Boolean changed Z3's default printed identifiers.
Solver allocation IDs are confined to lookup in the printer's in-memory table.
No user name, timestamp, filesystem path or solver status enters a script.

The persistent `smt` query reads a contract, its subject's type-check result
and each direct callee's contract projection. It performs no solver checks.
A callee implementation change can require regenerating that callee's
formula while leaving its caller's conditional formula reusable. A statement
change affects both. Target, JIT worker and solver timeout are irrelevant to
rendering. The emitter, symbolic executor, Z3 version and semantic limits are
part of its query identity. Query output hashes cover script bytes. The
verification query continues to depend on actual proof outcomes.

## Interfaces

The native [SMT API](../../include/graphc/Verification/SMT.h) takes an engine
configured by `registerVerification`. A proof request selects its contract.

- `smtObligation` and `graph.smt` give one conditional formula pair. The API
  reports assumption UUIDs that must be checked separately. A draft can have
  unestablished or cyclic assumptions.
- `smtPlan` and `graphc smt DB NEW_DIR [--root UUID]` resolve all reachable
  obligations first, reject cycles and enforce the static call-depth limit.
  Omit the root for every contract and proof request. An empty set is an error.
  Pin a view with `--branch` or `--snapshot`. Use `--no-cache` to regenerate
  from graph data without trusting cached queries.

A script is limited to 2 MiB. A plan includes at most 4,096 contracts and
a 128 MiB budget for scripts and references, charging 40 bytes per reference.
GraphC creates a new directory, writes both scripts for each contract and
writes `manifest.jsonl` last. Discard incomplete directories after I/O errors.

Manifest version 1 starts with a header giving the semantic snapshot digest,
optional selected UUID, semantics version, contract count and call depth.
Rows follow in deterministic dependency order. Each records the contract
and subject UUIDs, local revision digests, statement digest, ordered
assumption UUIDs, logic and both file descriptions. Script filenames use
`<contract UUID>.<part>.smt2`. The `smtlib2` and `smt-manifest` hash domains
cover the exact file bytes including newlines. A manifest hash only identifies
a bundle. Users must bind the bundle to a trusted translation of the intended
graph independently of a person supplying the files.

## Reproduce the checks

[examples/replay.py](../../examples/replay.py) generates a fresh local bundle
with reuse disabled and checks both scripts per contract using the selected
solver. Its optional cvc5 path uses a Python package outside the compiler
dependency tree. Z3 4.16.0 and cvc5 1.5.0 each returned the required 14 answers
across the release, population-count, telemetry and page-capacity examples.
For the release and population-count fixtures, bundle digests matched across
macOS ARM64, Ubuntu ARM64 and translated Ubuntu x86-64 on one Mac, including
the Ubuntu Z3 4.8.12 builds. The [unit tests](../../tests/Verification/SMT.cpp)
also replay invalid properties, failed assumptions and an empty input domain.
