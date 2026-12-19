# RFC 0110 — Owned sequence contracts across calls and control flow

## Decision

Use the existing allocation model for contracts and behavior queries over
flat owned, mutable and borrowed parameter sequences. Give each imported
argument its own block, charged in argument order at its exact capacity
including the descriptor. The precondition runs before import. Import
failure is a guard named `argument_import`. A postcondition sees the
original arguments and the returned owner. It observes memory after
lexical cleanup and before marshaling the result. Imported loans and the
returned owner remain live. Read-only contracts without storage observations
can still reason from already admitted arguments.

Use the same ownership check as lowering for parameter, binding,
`try_alloc` and accumulator cleanup. A move consumes its source. Mutable
loans operate on the original block. Old array and bulk write terms are
immutable snapshots. For a conditional transfer, both arms consume the
same bindings and no loan escapes. Select the live block, capacity,
contents and guarded writes under a single fresh symbolic tag. This
changes neither physical use nor peak usage. An unrolled loop transfers
the accumulator only on active iterations. Literal bytes contain the
original UTF-8 bytes and literal strings contain Unicode scalar values.
Charge the canonical storage cost and check both allocation outcomes.

A `fresh_arena` result describes entry from outside the program. It
cannot be used as a summary in a populated arena. For a contract using
`arena_calls`, expand every collection callee using its checked function,
precondition and lexical cleanup in the caller's arena. Continue to require
the callee's own independent proof. The behavior query expands the actual
supported call closure. None of these steps assumes an entry postcondition
at a call site. Contract, behavior and SMT query versions advance to 17,
2 and 14. Checked source, child body and proof dependencies remain local
to the affected queries.

## Bounds and evidence

Element and bulk sequence reasoning is symbolic in the input length.
The expansion ceiling is 64 loop steps and 4096 elements per owned literal
within the ordinary formula budget. Guards enforce the declared loop
bound. Mutable inductive checkpoints, nested storage, imported or returned
hash tables, conditional table transfers, buffered external calls and
symbolic UTF-8 decoding remain outside this model. A solver proof is
relative to the graph semantics, ownership checker and arena model.
The runtime is checked separately.

`api.storage_proofs` compares actual worker results and memory accounting
with proofs and replays allocation failures. It checks Unicode, arbitrary
positions, post-mutation snapshots, cleanup, branch choice, accumulator
replacement, child edits, refused proof reuse and cached versus uncached
artifacts.
