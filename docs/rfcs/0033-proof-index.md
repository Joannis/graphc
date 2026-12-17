# RFC 0033 — Checking every position in a sequence

A claim about a loop's length and final result can miss reordered data.
Semantics version 7 introduces one proof-only arbitrary i64 expression,
`["proof_index"]`. Use it in a contract's `ensures` or `invariant`. Each
occurrence in the same verification obligation denotes the same word.
There is no new runtime parameter or executable operation.

## Example

A byte copier with an input and output capability can use this body.

```json
["fold",16777216,["input_length"],0,["emit",["byte",["local",1]]]]
```

Its contract can specify the exact output length and all bytes. Use
`true` for `requires` and the following predicate for `ensures`.

```json
["and",["eq",["output_length"],["input_length"]],
 ["if",["and",["ge",["proof_index"],0],["lt",["proof_index"],["input_length"]]],
   ["eq",["output_byte",["proof_index"]],["byte",["proof_index"]]],
   true]]
```

For the loop invariant, replace both occurrences of `["input_length"]`
in this predicate with `["local",1]`, the completed iteration count.
For an empty prefix the implication holds without reading any bytes.
Use `if` for this implication. A Boolean `and` evaluates both operands.

The [Base64 program](../base64.md) uses the same construction at a
different granularity. For every completed group `i` it relates up to
three input bytes starting at `3*i` to four bytes starting at `4*i`.

## Meaning and compositional use

For every admitted invocation and every 64-bit pattern `p`, the guarantee
must be safely evaluable and true when `proof_index = p`. A precondition
cannot depend on this word. A verifier checks the precondition's domain
independently. The word cannot occur in an executable expression, a
runtime assertion or a sampled test. The C++ API provides
`checkPostcondition` for formal postconditions. `checkPredicate` remains
appropriate for preconditions and empirical properties.

The proof fixes one arbitrary `p` across [initialization, preservation
and exit](0026-loop-invariants.md). It checks the invariant at that word
at every step. Since an executable expression cannot observe the proof
word, this establishes the property of the same execution for all words.
The claim may ignore out-of-range words, but it must do so explicitly.

A proved callee also satisfies its postcondition at the caller's word.
[RFC 0046](0046-equivalence.md) adds bounded instantiation at direct
element reads and output positions relative to a callee slice. The
available facts can still be insufficient. A countermodel using an
abstract return or a loop checkpoint yields non-reusable `unknown`.
Stronger specifications or
additional proof rules may be needed. No quantifier syntax or automatic
induction over arbitrary recursive definitions is available.

## Solving and replay

The violation formula contains a free 64-bit constant `proof_index`.
A satisfiable violation selects a particular value. An unsatisfiable
violation excludes all values. This keeps the existing quantifier-free
bit-vector and array logics. The [portable script](0021-smt-replay.md)
contains the whole violation, denoted `V` below.

When both a checkpoint and a proof word are present, the built-in solver
checks two complementary parts of the same formula.

1. `V` and `proof_index == loop_index`
2. `V` and `proof_index != loop_index`

Equality often simplifies input and output offsets for the byte appended
in the current iteration. The second case includes previous bytes and
out-of-range positions. Both parts must be unsatisfiable to establish
the guarantee. If either is inconclusive, stop without publishing a proof.
The split applies to the whole violation, including initialization and
exit. No equality is assumed globally. Every solver invocation is counted.

Only input lengths, output lengths and loop checkpoints have a known
small upper bound before verification. Their free words have enough bits
for that inclusive bound (25 bits at 16 MiB), zero-extended to 64 bits.
The verifier still checks the exact bounds and uses ordinary 64-bit
arithmetic. The proof word, parameters, loop state and results retain
their full domains.

A SAT diagnostic includes `counterexample.proof_index` when the word is
used. The `unsigned-lex-v2` concrete witness order selects input length
when present, arguments, input bytes and finally the proof word, each
ordered by its unsigned bit pattern. Reproduce the executable case using
the ordinary arguments and input. The output comparison may require the
reported proof word. Inconclusive minimization leaves the observation
non-reusable. Abstract models are never concrete test oracles.

## Solver budgets

The launcher can set `--solver-ms 1..60000` and
`--solver-rlimit 1..100000000` for CLI and MCP verification. Defaults
remain 3,000 ms and 5,000,000 Z3 resource units per check. The resource
limit is solver-specific, independent of the wall clock. Both values and
the solver version are already part of query identity. An agent can
inspect them through `graph.describe` with topic `policy`. Lowering a
budget cannot turn an old success into evidence for a new configuration.

See [the verifier tests](../../tests/Verification/ProofIndex.cpp) for
both cases, invalid scopes, caller assumptions, concrete witnesses,
replay and budget exhaustion.
