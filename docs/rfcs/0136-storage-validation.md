# RFC 0136 — Validate storage and buffered calls across CPU lowering

## Decision

The CPU stages of `validate_translation` revision 8 check the sequence of
interactions with the worker's C memory context. The input domain includes
every imported owner and view, using arbitrary opaque ticket words and
arbitrary offsets and lengths. A functional heap proof continues to use the
[arena semantics](0110-storage-proofs.md). Keep this translation proof
independent of the heap representation and of provider implementations.

## Reference and observations

Use the typed function evaluator with a symbolic worker at the storage
boundary. For each request, record the checked node, expression site, command,
format, descriptors and operand words, including record offsets, masks, sort
order, failure mode and lexical releases. Obtain releases from the ownership
checker. Parameters use site zero. Every active invocation of a command gets
an independent arbitrary valid answer. Compare the entire request before the
lowered code may observe its answer. A synchronous worker failure terminates
both executions at the same prefix. For recoverable commands inspect the
returned status or ticket and follow both paths. For owned literals compare
the kind and exact content digest of the indicated bytes and require the
slot to be initially zero. Model both a successful transfer and an allocation
failure with no ticket.

Reuse [ordered calls](0135-call-validation.md) for all operations in one
invocation. A buffered adapter also has to match its checked buffer layout,
output kind and context pointer. A storage emit has the additional implicit
input of the current output position. Its successful result contributes an
arbitrary shared byte span of a length that fits the remaining sink. Compare
the resulting cursor and every reported byte as in [RFC 0134](0134-byte-validation.md).
All later graph calls share the same memory context.

Check the LLVM or native eight-argument entry, including stack arguments on
x86-64, private scratch space, volatile register destruction, literal
relocations and the actual worker helper declarations or call destinations.
Only reply slots are specified after a storage command. Keep pointer origins
separate. Validate all 64 bits of a format, descriptor or payload word.

## Limits and trust

The report includes `memory_commands`, `memory_model` and
`runtime_checked:false`. The bound counts possible events after expansion,
including events in mutually exclusive arms. Verify adapter permissions,
provider conformance, ownership checking and the runtime separately. Trust
the worker to dispatch according to the C protocol, return canonical values,
allocate nonzero tickets on success, terminate on synchronous failure and
preserve disjoint memory outside its contract. Linker and OS behavior stay
outside the model. An abstract disagreement may depend on an impossible
heap history. Return non-reusable `unknown` and withhold concrete witnesses
in that case. No ticket becomes a persistent value.

Storage validation requires the same source and candidate ID and a
precondition independent of storage. Runtime-sized collection loops are
unresolved. Finite folds are subject to the existing expansion bounds.
To avoid expanding infeasible iterations, the checker may prove a subset
of path conjuncts unsatisfiable. An inconclusive pruning query retains
the entire path. Final comparison always uses the full conditions.

## Tests

`api.memory_validation` checks nested records, sorting, borrowing,
allocation recovery, calls, transfers, output interaction and buffered
adapters at both optimization levels on each CPU. It exercises the worker,
policy, callee invalidation and warm versus uncached verification.
Mutation tests change a silent release, ticket, literal and initial slot in
the IR and in separately emitted objects. No mutated object is executed.
