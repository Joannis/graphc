# RFC 0142 — Carry native cleanup failures through using and lease

Status: implemented. Extends [RFC 0068](0068-resource-lifetimes.md).
Applies to both existing native provider layouts. Adapter probe version 2.

## Release protocol

Standalone adapters may call `graphc_native_release_failed(void)` synchronously
inside a final destructor. An invocation outside destruction terminates the
activation with a protocol error. The optional symbol changes neither the
provider struct layout nor the resource ticket. A provider built against this
extension requires a launcher that defines the symbol. Older providers that
never signal an error are trusted to have completed their own cleanup.

Consume the token before invoking a destructor. Releasing a retained ticket
with other references left returns true. The final owner returns false if
any failure was reported. Persist this outcome in a recording. A descriptor
offered for pooling on that path is discarded, even when the offer preceded
the failure. Never retry a failed close on a possibly reused descriptor.
Emergency cleanup attempts the remaining destructors and fails the invocation
if one signals failure. Cleanup cannot establish the state of a partially
committed external operation, and worker termination can still prevent it.

## Typed control flow

New source expansion for `using` requires boolean cleanup. `lease` requires
boolean release and discard and accepts an optional final failure expression.
On false evaluate the explicit failure arm, dropping an owned continuation
value before replacement. If omitted, trap at the cleanup site. To preserve
outer cleanup on a normal error use an explicit arm. `defer` continues to
sequence ordinary expressions. Earlier snapshots already contain their
expanded primitives and retain their identities.

## Validation

Exercise a live destructor reporting failure, default assertion, explicit
error and subsequent successful release in fresh and warmed builds.
The pooled test offers a stream, reports failure and checks that the next
request opens a fresh descriptor using an independent listener. Replayed
booleans never count as observations of OS resources.
