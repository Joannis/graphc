# RFC 0092 — Discovery of checked inductive and intermediate facts

Status: implemented.

`graph.discover_invariants` proposes annotations for a closed graph. A contract
supplies the requested precondition and exit guarantee, independent of any
current checkpoint. A function can instead receive proposed predicates.
Read-only memory follows the same modeled fragment as contract verification.
Calls, mutable arenas, task groups and external I/O are outside this search.

Find one unconditional outer fold or each with the existing induction selector.
Generate recurrence templates from the seed and step, including constant and
affine updates, conditional counter bounds and simultaneous record fields.
Also try lifting a requested result relation to the checkpoint. Specialize a
direct loop relation to its exit count when possible. All such rewrites are
hypotheses. Integer overflow, partial operations and zero trips use the usual
graph semantics. The search is incomplete and bounded to 1–32 probes (default
16) and at most eight additional typed hints.

For non-loop expressions, try candidate equalities, inequalities and branch
alternatives. A one-based `site` selects an intermediate expression without
lexical dependencies. It is analyzed as a standalone expression over the same
inputs and precondition. No enclosing branch assumption is introduced.
Only a root proof produces a contract proposal.

Each `invariant_candidate` is an independent query parameterized by function,
site, precondition, checkpoint, exit predicate and verifier environment. The
existing symbolic checker requires an inhabited domain and checks initiation,
step, exit and operation guards. A satisfiable refutation of an annotation
may be an unreachable abstract checkpoint. Discard such candidates without
attaching a concrete counterexample to the program. Unknowns cannot establish
a fact and budget-dependent results are not reusable.

A discovery may establish a checkpoint without proving a requested exit.
Return partial facts and no proposed change in that case. Proposals create
a separate claim. Graph authorization, review and ordinary verification apply
before acceptance. No discovery result itself counts towards a commit policy.
