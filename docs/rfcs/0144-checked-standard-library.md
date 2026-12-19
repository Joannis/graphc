# RFC 0144 — Checked standard library releases

The bundled 3.0.0 packages use the existing typed Result representation for
recoverable failures. All eleven packages ship together on this major line.
The [source recipes](../../stdlib/checked.py) construct ordinary GraphC
functions, contracts, implementation records and test nodes. Execution and
verification follow the existing worker and package paths.

## Release and dependency identity

A new `graphc init` requests `^3.0.0`. Calls retain their stable public
UUIDs. Changed signatures and law revisions require review in a new graph.
An existing installation stays locked to its artifact digests. Bootstrap
repair reconstructs its old catalog by limiting each bootstrap package to
the release in the lock, including the earlier eight and ten package
manifests. The repair rejects a disagreement with a surviving source pin.
Ordinary `stdlib build` includes all 44 releases. This change uses existing
content keys and package formats. A test pins all historical digests.

An altered signature, capability or specification receives its own
descriptor. Unchanged capabilities retain their identities. The named
generic families `clamp_ordered` and `prefix_at_least` preserve the proven
ordered-domain and prefix-count laws. The ordinary `clamp` and
`first_below` exports can report invalid bounds and absence. Reusing the
old schemas for a tagged carrier would overstate what those proofs establish.

## Outcomes and ownership

An ordinary result has exactly one active arm. For example, an empty
collection gives `{"error":"empty"}` for `min_index`. Position zero is
always a witness when returned. The lower bound of a sorted vector may
legitimately equal its length. This is the insertion position after every
element. The `get_or` family uses a fallback supplied by its caller.

Callers branch on the tag, use `try` or return the result intact.
The [checked ID example](../../examples/stdlib/verified.py) uses
[composition recovery](0078-checked-composition.md) to return each failed
stage immediately. Its theorem distinguishes an oversized snapshot, a
non-ASCII window, bad syntax and a failed range check. The theorem covers
the worker input snapshot. It assumes no live file behavior.

Result arms currently hold inline values. A recoverable decoder or parser
therefore borrows its input and takes an exclusive loan of an existing
destination. It appends on success and returns the number of new elements.
The destination's logical contents stay intact on an error. Operations
either validate and reserve before writing, or build private scratch data
and publish it with `try_extend`. The latter strategy also covers file
reads and JSON parsing, where a late failure could invalidate earlier
blocks or tokens. Allocation accounting includes scratch storage. A failed
attempt may consume work and change the observed memory peak.

The strict owner-returning forms still fail the invocation on invalid
input. This permits ownership transfers without an artificial empty
owner or an unchecked status field. Their metadata identifies the
recoverable alternatives. Some operations, including JSON Lines grouping,
retain only a strict form. Input import, worker interruption, output and
execution limits, ownership violations and failed assertions remain
invocation errors. The caller must handle these at the execution boundary.

HTTP request records are ordinary values. A status of 200 alone gives no
authority to index into a byte view. Header lookup reparses the bounded
message and compares the supplied metadata before scanning any field. For
duplicate detection, the caller may advance `fields_at` to a later line
boundary through the final blank line. The cursor is range checked before
reading its preceding CRLF. Malformed metadata gives `invalid_request`.
Each lookup pays for validation, including chunk framing when present.

## Provider trust

The three file and clock wrappers carry `inline: true`, typed external
interfaces and explicit permission requirements. The provider protocol is
still `graphc.provider/1`. Its endpoint names now end in `_checked` so a
legacy provider cannot satisfy the new grant by name. Each replay pins the
actual typed signature and records tagged responses. The example launcher
defaults to the new interfaces and grants historical ones only with
`--legacy`.

The wrapper checks the offset and total byte range before issuing calls.
It rejects oversized read replies and invalid write counts, stops on a short
read and treats a short write as failure. It never retries. Earlier writes
and partially completed blocks may already be visible. Grant denial,
malformed transport replies and worker failure do not produce an ordinary
data result. A successfully transported file error is a typed error arm.
The provider is trusted to describe the actual file or clock accurately.
Replay establishes only the recorded interaction.

## Validation

[The integration tests](../../tests/Integration/stdlib_errors.py) compare
signed arithmetic to independent integer calculations, exercise empty and
absent outcomes, inspect output after late parse and allocation failures,
check a four-stage composition and compare warm and fresh verification.
They run live file and clock providers in child processes and replay a
recording after removing the file. The tests for dynamic JSON and decoding
are empirical. Only attached, successfully proved contracts support
universal claims. See the [migration guide](../stdlib.md#checked-results).
