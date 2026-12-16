# 0022 — Expression locations in failure reports

Accepted. Native ABI 4 and worker protocol 6. Graph encoding and program
semantics are unchanged. [ABI 5 and protocol 7](0023-output.md) retain
guard sites for byte writers.

## Revision-local sites

A site is the **one-based** position of an expression in a preorder walk
of the original body. Visit the parent before its operands and visit
operands in source order. Record fields use their canonical sorted order.
A literal counts once, regardless of how many machine words it occupies.
Attributes such as a callee UUID, array length, record field name and
iteration bound do not count. A function-level failure has site zero.
Do not compare sites across revisions.

`sem.guard` takes a default-zero integer attribute called `site`.
The materializer assigns sites before optimization, based on the checked
tree. Its temporary map uses the addresses of distinct expression instances
to distinguish identical siblings. The addresses never enter the IR or a
persistent record. No runtime source map is needed on successful execution.

## Native calls and worker

Rebuild native objects and C callers together. The failure handler now
has a fourth argument. The handler must terminate evaluation.

```c
_Noreturn void graphc_fail(int64_t code, uint64_t high, uint64_t low,
                          uint64_t site);
```

The generated handler writes a JSON diagnostic with `error`, `node` and
`site` to standard error. Use the same graph snapshot and pass the reported
UUID and positive site to `graph.expressions`. Choose either `site` or
`path`. Both return the ordinary editable paths described in
[0018](0018-expression-paths.md). Use the returned revision to guard a
subsequent edit. Site zero, for example on call depth exhaustion, has no
expression to select.

The [worker protocol](0020-worker-filter.md) changes its request version to
6 and reply magic to `47 43 52 06`. A guard reply ends with the original
case byte and 16 UUID bytes followed by a two-byte unsigned big-endian
site. The supervisor checks the range, linked function membership and the
presence of that site in the referenced body before reporting an expression
location. Invalid frames are infrastructure errors. All programming language
limits on depth and expression count still apply.

## Evidence

A runtime guard in the JIT or a test refers to the actual failing function,
which can be a callee of the requested entry. Its `location` contains
`field`, `path` and `operation`. Source lookup on a test failure goes through
the tracked query context. Sampled predicates report the operation that
failed during evaluation or the whole predicate when it evaluated to false.

A solver counterexample identifies the checked expression selected by
the model. Safety failures point to the failing operation, a violated
postcondition to the root of `contract.ensures`, and an unsatisfied callee
requirement to the call site in the caller. The reported `node` is the
function for a body and the contract UUID for either predicate. Symbolic
callee results may be abstract. A location does not make an abstract
counterexample concrete. Repeated loop iterations point to one source
site. There is no dynamic stack trace or iteration trace.

[The end-to-end test](../../tests/Integration/locations.py) distinguishes
identical operations in opposite branches following a multiword literal,
checks their locations across optimizations, JIT, standalone code, test
evidence and SMT, and repairs the graph using revision-guarded edits.
