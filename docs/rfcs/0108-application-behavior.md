# RFC 0108 — Application behavior over typed call traces

## Decision

An application may require a named set of behavioral theorems alongside
its ownership and information-flow obligations. For a single invocation,
`graph.verify_behavior` uses the ordinary GraphC typed predicates, path
guards and symbolic execution of **all** bodies in the selected call
graph. This includes installed functions. For histories, an application
can require a [temporal analysis](0094-temporal.md) of its
event handler. No new proof store or trusted annotation is involved.

In the single-invocation model, every completed inline host call produces
a fresh, arbitrary canonical value at its declared result type. Even two
successive reads with identical arguments may disagree. An earlier failed
guard stops a path. Input bytes, output cursor and any modeled local arena
belong to the invocation. Every reached guard and the postcondition must
hold for every legal reply stream in a nonempty domain. Exceptional
termination of a worker or adapter, acceptance by a specific host,
persistence of writes and scheduling are separate concerns.

## Request and result

The function query takes `requires` (defaults to true), `ensures` and an
optional `covers`. In addition to normal contract expressions, the last
two predicates can use the following observations. Indices are zero-based
integer literals.

| Expression | Type and meaning |
| --- | --- |
| `["call_count",name]` | i64 number of calls of this operation |
| `["call_order",name,i]` | i64 position of occurrence i among all host calls |
| `["call_arg",name,i,j]` | Argument j of occurrence i at the declared type |
| `["call_result",name,i]` | Return of occurrence i at the declared type |

Calls in inactive branches consume no positions. Selecting an absent
occurrence fails definedness. Use `if` to guard projections because
`and` and `or` evaluate both operands. Reject undeclared operations, wrong
types, out-of-range indices and unknown fields. Only formal `ensures` can
use a universally quantified `proof_index`.

After discharging the universal obligation, `covers` asks for at least one
defined path satisfying another predicate. A handler that always fails
cannot satisfy a required success scenario. A scenario in the abstract
host model alone does not establish feasibility with a particular adapter.

A `graphc.behavior/1` answer carries the statement and closure digests,
boundary, scope counts and status. A refutation can carry a typed
`graphc.replay/1` transcript. Such a counterexample refutes a claim about
arbitrary replies. Only a separate adapter test establishes whether these
replies can occur on a concrete system. Noncanonical witnesses and solver
exhaustion cannot enter the reusable cache.

## Enforcement and identity

The `verify_behavior` revision 1 query depends on tracked typed bodies,
the semantic request, the symbolic implementation and solver identity.
The existing query version recipe also hashes the shared symbolic code.
An unrelated function edit has no effect. `graphc.policy/2` accepts this
operation on a function with the same request. Checks at the launch policy
boundary still apply independently of any source project.

The optional `behavior` field inside `graphc.obligations/1` maps 1–32 names
to analysis rules. A missing operation means `graph.verify_behavior`. A
missing subject means the entry. Application source aliases in `id` are
bound during staging. Each selected component must be statically reachable
from the entry. Reports include a path and distinguish entry theorems from
component theorems. Reachability does not imply execution or establish that
a caller meets a component's precondition. Prove a caller property at that
caller when it matters. The behavior map participates in source review,
effective policy hashing and native link rechecks. Older readers reject
unknown policy fields. Descriptors without behavior keep their existing
meaning and digest.

The verifier rejects incomplete proofs, including unsupported subjects.
The initial domain is acyclic synchronous functions with inline host
arguments and results. The query admits up to 256 functions and 16 MiB
of typed bodies, 256 expanded external sites and 128 projections per
predicate set. Standard expression and solver budgets apply. Buffered
adapters and delegated tasks need separate models. No transcript is
taken as proof of resource release, isolation or durable storage.
