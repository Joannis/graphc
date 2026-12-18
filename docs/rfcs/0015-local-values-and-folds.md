# RFC 0015 — Local values, bounded iteration and bit operations

Version 2 of the executable semantics extends the prefix encoding. Old scalar
payloads retain their canonical representation. The built-in type, generator,
execution, property and contract queries use new implementation versions.

## Bindings and iteration

- `["let", initializer, body]` evaluates the initializer once. The result is the
  body evaluated with an extra immutable local value.
- `["local", n]` reads the nth enclosing local, counting from zero at the most
  recent binding. A call always starts with its own local scope. An argument
  index is independent of the number of enclosing bindings.
- `["fold", maximum, count, initial, step]` evaluates the i64 count and checks
  that it is between zero and the declared maximum inclusive. The maximum
  must be an integer literal from 0 to 16,777,216. Failure raises the
  `bounds` guard (ABI reason 4) **before** evaluating the initial value.
  Evaluate the initial value once, even for zero iterations. For each i64
  index in [0, count), evaluate the step with the current accumulator as local
  0, the index as local 1, and all outer locals starting at 2. The step must
  return the same type as the initializer. The last accumulator is the result.

The typed expression encodes the maximum or local index in its existing numeric
slot. Lower iteration to `scf.for` with an SSA loop-carried value and a signed
i64 induction variable. A single unsigned comparison against the nonnegative
maximum rejects negative counts. Use zero as the unreachable fallback bound
after a failed guard. Iteration is separate from the function-call depth budget.
Nested loops can execute substantial work. The bounded worker still enforces
its overall limits.

The assertion policy protects the initializer of a local used in a guarded
body. An assertion in a loop step conservatively protects the entire recurrence.
A change to the iteration count or previous iteration's result can change the
guard's meaning even if the predicate itself did not change.

## Bit-vector semantics

All six operations take two i64 operands and return an i64. The operations
`bit_and`, `bit_or` and `bit_xor` operate on each bit independently. Use the
low six bits of the second operand for `shl`, `lshr` and `ashr`, including for
negative operands. A left shift discards high bits and fills with zero.
A logical right shift fills with zero. An arithmetic right shift repeats the
sign bit. The generated IR masks shift counts before shifting.

## Verification

The SMT translation unrolls at most 64 iterations per loop. An explicit
[invariant](0026-loop-invariants.md) allows induction over one outer loop. Every unrolled step
has a path condition requiring its index to be less than the actual count.
A skipped assertion, call or division has no obligation on that path. An invalid
bound in the executed program remains a safety violation. The existing 65,536
operation expansion budget applies across nested loops and call specifications.
Return `unsupported` when either limit is exceeded. The empirical predicate
interpreter has a separate 65,536-operation budget per case. Exhaustion is
inconclusive. A concrete invalid loop bound in a property fails that case.

Before unrolling a repeated step, the translator may reject it if a lower
bound on the required slots already exceeds the remaining budget. Count
the width of each guaranteed visit. Count the bound and initializer of a
nested `fold` once and its step at the static limit, including zero.
An induction checkpoint or specialized storage operation contributes only
its own width to this estimate. Stop counting above the translation budget
and check multiplication before performing it. Every admitted expression
still incurs its normal charge. This shortcut can only return `unsupported`.
It supplies no execution bound or proof. The symbolic query implementation
stamps change, while the formula limits and evidence formats stay the same.

[Population count](../../examples/popcount.json) uses every bit position of its
input. Its contract establishes the result range. The attached tests and the
independent native differential check examine the actual counts.
