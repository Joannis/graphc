# RFC 0132 — Quorum-gated release deployment and offline activation

## Roles and operator inputs

Use a [reviewed release](0131-release-bundles.md) and a private
`graphc.fleet/1` document at each site. Distribute this configuration
independently. The fleet digest covers its entire canonical value. Each
key generated with `graphc cache keygen` has a distinct worker pin. Use
one coordinator key with **one authoritative journal**. Use one key and
journal per replica. Keep all private keys out of transfer directories.

```json
{"format":"graphc.fleet/1","name":"scores",
 "issuer":"<publisher pin>","coordinator":"<coordinator pin>",
 "members":{"east":"<east pin>","west":"<west pin>","north":"<north pin>"},
 "quorum":2,"audits":1,"required":["east"]}
```

Require 1 to 64 distinct named replicas and a positive quorum.
`required` names mandatory members and `audits` requires a minimum
number of independent cache-disabled reviews. Both default to empty
or zero. A threshold of two and an audit minimum of one allow east
and either other member when at least one audited. There is no implicit
majority requirement. Reconfiguration requires a separately approved
fleet. The coordinator and replicas use the [runtime journal](0121-durable-live-state.md)
to pin the fleet and role on first use.

## Protocol

All steps below use `graphc deploy`. DIR is a local copy of a private
content-addressed transfer directory. Copy digest-named files between
sites out of band. State directories CONTROL and NODE are private
and durable. Never copy a journal as the transport. Configure the
same launcher options as the release at each replica.

1. `propose CONTROL DIR --fleet FILE --sign COORD --release ID --previous
   none --probe FILE` checks the issuer, predecessor and interface.
   After the first generation, supply the active decision digest as
   `--previous`. The coordinator signs `graphc.proposal/1` with the fleet,
   release, previous decision, next epoch and a probe of at most 64 KiB.
   The probe gives `args`, an `expected` return value, and `input` and
   `output` exactly when declared. Never put secrets in a probe.
2. `prepare NODE DIR --fleet FILE --sign MEMBER --proposal ID [--audit]`
   reconstructs the reviewed plan under the local policy and installs
   each release in a separate store. A requested audit uses an independent
   store before evidence import. Run the exact probe in a child worker
   using only the reviewed objects. Persist a successful readiness claim
   before signing it as `graphc.ready/1`. Its payload binds the member,
   audit status, proposal including predecessor and probe, reviewed
   evidence and artifact. Return the receipt to the coordinator. A retry
   rechecks the installation and reissues the receipt. An upgrade from
   unaudited to audited runs another probe and a fresh audit.
3. `commit CONTROL DIR --fleet FILE --sign COORD --proposal ID
   --ready east=ID --ready west=ID` validates every supplied claim and
   the quorum. The `graphc.decision/1` payload binds the fleet, proposal
   and canonical mapping from distinct member names to signed receipts.
   Compute its identity privately and retain all prerequisite documents.
   Compare and swap the predecessor in a single journal transaction
   before making a decision signature available. Two proposals may be
   prepared concurrently. At most one child can be authorized. Retry
   a lost response by repeating the commit at the same head or use
   `recover CONTROL DIR --fleet FILE --sign COORD --proposal ID`.
   Recovery rechecks and republishes only the exact committed records,
   even for earlier generations. Keep archives and cache batches separately.
4. `activate NODE DIR --fleet FILE --decision ID` validates the full
   authorization chain for the next local generation, its own successful
   readiness, the installed plan and the required interface. Retain the
   signed documents locally before advancing the active pointer. A member
   outside the quorum can catch up by preparing and activating each
   missing generation in order. A rollback is another proposal, even
   when a prior installation can be reused.
5. `status LOCAL --fleet FILE` reads the local head.
   `run NODE --fleet FILE --decision ID` takes one JSON object with
   `args` and optional `input` on stdin. The request linearizes at
   the read of the active head. Verify the retained decision chain and
   installation under local pins and policy before running the native
   entry in a fresh worker. The request may finish on the old snapshot
   during activation. A stale decision at admission fails with
   `conflict`. No shared directory is needed after activation.

## Trust and failure model

Trust the journal, storage durability and exclusive operator custody of
each role. Restoring a stale coordinator backup alongside a live signer
can fork this history. A quorum attests to readiness and audits at a
point in time. Fleet-wide consensus, instantaneous cutover, continued
availability and state replication are outside this protocol. The
issuer and the local toolchain remain trusted. Independent audits
establish agreement on the manifest. The probe checks one concrete
observation. Deployment grants no package adapter, filesystem or
network permission to the program. Unreachable staged images or
documents can remain after failures. Retain the stores and history
needed by in-flight requests and recovery.

[Integration tests](../../tests/Integration/deployment.py) use distinct
site directories, a race between two signers using the same coordinator
journal, damaged and missing files, a disconnected replica, a failed
probe, a lagging member, a rollback, and binary I/O.
