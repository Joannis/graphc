# RFC 0050 — Standard packages and equivalence through storage

## Packaging and authority

Ship the standard functions as [versioned graph libraries](0049-versioned-packages.md).
The [authoring sources](../../stdlib/) use Python at build time to construct
ordinary typed expressions and test fixtures. CMake embeds the input to
the catalog builder in the CLI. This keeps generated source, target objects,
evidence caches and host paths out of the distribution format.
A function's UUID is derived from its fully qualified name, independently
of its release. Contract and test UUIDs derive from the subject and role.
Renaming a published export requires preserving the original identity.

`graphc stdlib list [PACKAGE]` returns the release manifests and public
descriptors. This operation describes the available sources. It makes no
claim about successful verification in the current environment.

`graphc stdlib build DIR [--config NEW_FILE] [--jobs N] [--no-cache]`
assembles each source in a private graph. Resolve its declared dependencies
among previously assembled releases. Use the normal installation plan and
verify the complete candidate under `tested`, including every attached
obligation, before packing. Report dependency checks separately from the
final verification of each library. Reuse depends on the ordinary query
engine. All native test execution takes place in the worker. The builder
accepts no live provider grants. Time and file tests use exact recordings.

Only after all releases pass, store their immutable artifacts and build an
index from precisely that set. A prior file in the same directory cannot
become an implicit trusted release. Write the optional sources document
exclusively. Only a launcher that selects the document with `--packages`
uses that source. Installation still requires specification access and
reruns local policy. No package is published or selected implicitly.
See the [library guide](../stdlib.md) for the public behavior.

## Storage congruence

An arbitrary mutation requires more than equal return values. For example,
two updates of a borrowed map can both return zero and append different
values. Extend [paired comparison](0046-equivalence.md) with a sufficient
structural proof for functions with collection interfaces and callers of
those functions. Keep the restrictions on local fresh-arena theorems.

1. Resolve the entire acyclic, capability-free call closure on each side.
   Apply the existing limits on count, typed size and static depth. If a
   collection interface is outside the read-only symbolic model, mark that
   path and its callers as requiring storage congruence. Require a literal
   true precondition and no contract cuts.
2. Start from the same argument contents, arena state, budget and output
   prefix. Match every typed operation and its operands in evaluation order,
   including the binding structure, owner moves, cleanup, guard sites,
   projections, capacities, calls and writes. Unchanged typed closures
   need no further checks. Revisit descendants when any closure changes.
3. Within a matched context, lift a changed binder-free expression made
   solely of `i64` and Boolean literals, variables, operators, conditionals
   and guards. Quantify up to eight free variables, distinguishing locals
   from arguments and preserving their types. The existing paired solver
   must prove equality of result and first guard reason for all assignments.
4. Recursively match changed writers and memory users. An unconditional
   proof of a non-writing callee with no memory effects can be reused by its
   checked query key. Matching a writer structurally preserves the behavior
   of a call after an arbitrary prefix, including output limit failures.
   Check at most 32 changed fragments and non-writing premises per comparison.

With equal incoming states, every matched step either fails in the same way
or reaches equal successor states. This includes a failed fallible growth
and its cleanup. Induction over the steps covers unchanged loops without
unrolling them. An unproved premise leaves the comparison unsupported. A
counterexample to a local substitution might be unreachable from the caller.

## Compatibility

Bump the private `equivalence` query to version 4 and include the new source
in its stamp. The two typed closure digests, precondition and solver identity
remain inputs. Report `storage_congruence`, the UUIDs of proved callee
premises and the count of scalar checks. A warm hit runs no solver.
This change preserves executable semantics, object ABI, worker protocol,
storage schema and graph payloads.

The [acceptance test](../../tests/Integration/group_jsonl_test.py) pins
`std.encoding` 1.0.0 transitively, then reviews and applies 1.1.0 with
the same application manifest, entry and tests. The new hexadecimal
decoder folds ASCII case. The solver checks every signed input, including
the rejected characters. The result composes through Unicode escape
handling and mutation of a map of string keys to integer vectors.
