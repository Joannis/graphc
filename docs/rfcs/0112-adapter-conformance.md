# RFC 0112 — Operator-controlled native conformance and trust accounting

## Decision

Keep live execution out of the evidence cache. Reuse an ordinary passed
single-case unit or integration test with a typed result, at least one
recorded call and no stdout effect. `graph.adapter_plan` accepts its UUID
and returns `graphc.adapter-plan/1` with the subject, required grants,
per-operation counts and a test pin covering the revision, verification
key and output. A cached replay is never a live execution.

An operator explicitly opts into live effects with
`graphc build DB --root ENTRY --native LINKS --exe NEW --probe FILE`.
The `graphc.adapter-probes/1` document has a public environment label,
an options object, the exact sorted grant list and 1..32 distinct test
pins. Check every pin against current evidence before the first effect.
Use operator-selected fixtures. Options are passed only to children.
A failure can leave external effects from the current or earlier cases.
There is no general rollback guarantee. Services and classified commands
cannot record. The probe input limit is 16 MiB total with 64 KiB per
argument and 1 MiB for a command result.

Supervise one new child process group per case with an empty environment,
a bounded reply and the configured worker timeout. Only the child loads
an adapter. Run the linked candidate inside the private staging directory.
Check executable identity before execution and again before publication.
`--probe-stream` is an opt-in standalone command mode mutually exclusive
with file recording. It returns one bounded replay JSON line followed by
the command result. Fail if host emergency cleanup had to release a live
resource. Compare call order, all typed arguments, replies and result.
Match opaque handles by a one-to-one pairing of fresh creations, borrows
and releases. Retain neither launch values nor actual handles in reports.
Release observations show execution of the host release path. The native
destructor and resource health are still trusted.

## Evidence and gate

Successful runs return a content-addressed `graphc.adapter-observation/1`
in `conformance`. It includes environment, object and provider identities,
target, test pins, executable and resolution digests and the actual live
execution count. Provider identity includes the symbol, package and ABI,
object bytes, declared library selection, target and native checker stamp.
Allow a command to exercise its own subset of the service's grants.
Static lifetime, operation and grant checks still run on the consumer.

`--adapter-policy FILE` for builds and `--app-adapter-policy FILE` for
a project MCP launcher require `graphc.adapter-policy/1` with one matching
environment, 1..32 named required operations and 1..32 approved observations
(up to 128 tests). Bind this policy to application review. Recheck report
digests and activation pins, including the current replay evidence, before
linking. Recover coverage from those checked test bodies. No RPC accepts
operator files or launches a live probe. A `graphc.adapter-trust/1`
ledger accompanies native builds, including provider assumptions, observed
and unobserved operations, evidence references and an explicit zero live
execution count for revalidation.

The launcher authenticates the reports and fixture label. A content digest
alone does not authenticate a report. A changed dynamically loaded system
library, OS settings or external state can invalidate the environment
assumption. The operator must select a new environment and rerun affected
cases. Observations are empirical. Never promote them to universal proofs
or infer conformance of another command, transport, scheduler, disk or
remote peer. Transfer of proof claims across a trust boundary requires
independent evidence. No change to graph semantics or worker protocol.

## Validation

`api.conformance`, `api.buffers` and `acceptance.obligations` cover
replay versus live counts, dynamic arguments, wrong returns, failed and
stale tests, child failure, changed targets and providers, classified
commands and failure before executable publication. The local package
workspace also checks three Rally commands against a disposable SQLite
file and rejects an unobserved migration requirement.
