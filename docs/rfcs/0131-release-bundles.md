# RFC 0131 — Review, sign and independently check a portable release

## Plan

`graph.release_plan` accepts a committed native function UUID, optional
branch or snapshot, and optional verbosity. Check the entire snapshot
under the launch policy. Require reusable evidence. Resolve the entry's
library dependencies against the worker budget. Compute and check the
selected [object set](0009-release.md) against any translation or
reproduction pins. Include the result shape, effects, worker identity,
semantics, normalized policy digest and target identity. Sort and hash
the individual obligation, policy-analysis and reproduction records.
Report the number of obligations separately. A release with an empty
policy and no tests is possible. Its review cannot imply test coverage.

The review digest uses domain `graphc.release-plan/1` on the canonical
manifest. It excludes statistics, local commit numbers and physical
paths. Include both the semantic snapshot and the byte-exact archive
checksum. The latter uses the existing streaming snapshot encoder
without an output file. A rename can keep object and evidence identities
and still require a new release review. A selected entry has no external
provider grants. Graph releases cover native worker programs, including
bounded input and captured output. Checked source application files,
OS privileges and service adapter deployment remain separate.

## Operator-only exchange

`graphc release pack DB DIR --root UUID --sign KEY --if-review DIGEST`
reconstructs the plan in lookup-only mode on the chosen commit with
the operator's target, runtime limits and policy. Missing evidence,
a stale review or any imported cache in the producer store prevents
signing. Write the signed [cache batch](0130-analysis-exchange.md) and
the digest-named [portable archive](0011-portable-snapshot.md). Publish
a signed descriptor last. Repacking identical inputs and signer gives
the same release identity. A failed transfer can leave unreachable
files. Never infer readiness from directory contents.

Use the existing signing and immutable file primitives. A deployment
record contains the Ed25519 public key, detached signature and canonical
message. Sign the tuple
`["graphc/deployment/ed25519",1,role,signer,payload]`. The lowercase
signer digest must equal the independently supplied worker pin. Use the
role as the domain of the content digest of the complete envelope. The
`graphc.release/1` payload contains the plan, review digest and signed
cache batch digest. Each role is distinct from cache exchange. Treat
the directory as private. It contains graph data, test fixtures,
analyses, executable bytes and signatures in cleartext. Provision
signing keys separately. The MCP server has no signing, ingestion or
deployment operation.

## Verification

`graphc release show DIR RELEASE --trust WORKER` authenticates only the
descriptor. `graphc release verify` also validates the pinned archive in
a disposable store. It checks the signed cache source snapshot, imports
the authenticated batch and reconstructs the plan using matching
dependency traces under the receiver's own policy. Require equality
before committing the isolated graph. With `--audit`, first use a
cache-disabled engine on the decoded archive **before** importing any
object or evidence, and require the fresh plan to match. Report audit
and lookup statistics separately. This establishes agreement in the
stated environment. It relies on the local compiler, verifier, runner
boundary and toolchain. A trusted cache hit by itself remains an
assertion by the signer.

[Integration tests](../../tests/Integration/release_bundle.py) exercise
a directory copy between stores, parameterized evidence, metadata
changes, historical views, untrusted identities, damaged files, local
policy mismatch and rejection of signing from an importing store.
