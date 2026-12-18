# RFC 0073 — Checked project entry points and Result propagation

## Decision

Expose [checked applications](0072-application-obligations.md) at creation
and during editing. `graphc init --template command --checked` and its
service counterpart produce `graphc.app/2` with an empty operation map.
`graph.app_init` accepts the Boolean `checked`. Omitting it preserves
`graphc.app/1` and its installed package lifetime checks. A project can
opt in later by changing its descriptor.

`graphc obligations` delegates to `graph.app_obligations`. Both can run on
a draft before all the unit tests exist. Neither installs the draft or
grants native authority. Use `--locked` to require the existing portable
lock. An error in the analysis includes a source location when available
and the obligations outstanding on that path. An unchecked descriptor
reports `enabled: false`. Check the normal tested build before deployment.

## Propagation

A Result accumulator is common in parsers. Analyze a loop with one fresh
pending result in the accumulator. An iteration has to decide it or
pass it on. The step must return a Result without leaving extra obligations
or changing the state of any ticket. The loop result carries a fresh check,
including on the zero-trip path. A transition waiting for a particular
operation outcome cannot use this substitution. A pending result from
outside the initial expression must first be handled by its owner.

An `each` over a collection of Results creates a separate obligation for
the current element. The element enters the body as a local, without the
`at` expression that normally creates the obligation. Check the element
or propagate it into the next Result accumulator after handling the prior
one. Checking only one of these values leaves the other pending. Verify
the body even if a fixture supplies an empty collection. Checked drafts
that previously dropped or unwrapped this local without a test now fail
on both warm and fresh inspection.

A Result-valued branch joins freshly produced plain Results, including a
checked value propagated in the error arm. Preserve pending identities
created before the split. Compare identities against the original split
on both arms, even after moving the saved state. A negated condition
reverses the outcome of an operation. A plain `is_ok` may be conjoined with
another Boolean condition to share an error path. This cannot determine a
conditional ticket transition. Dropping the composite predicate leaves the
check outstanding.

These checks run on the typed graph at each inspection, verification and
build. The compiler, graph, cached query values and execution protocol are
unchanged. The control-flow analysis cannot prove correct recovery or
exclude an unwrap trap on every possible input.
