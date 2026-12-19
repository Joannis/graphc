# RFC 0130 — Exchange parameterized verification results

## Need

A signed version 1 batch in [RFC 0008](0008-cache-exchange.md) accepts
only twelve query names with null parameters. A policy which includes
a temporal model, a typed predicate or an object translation rule can
pass local verification and still be ineligible for export.

## Decision

Keep the same signed cache format and fixed domains. Use version 2
if a record or child edge belongs to the extended allowlist in
[Exchange.cpp](../../lib/Cache/Exchange.cpp). Original batches remain
version 1 and both versions are accepted. Never reinterpret a version
1 message as permission to import an extended query. The CLI reports
the selected version. Operator pins remain independent of the batch.
Optional `--expect-snapshot DIGEST` checks the semantic snapshot in
the signed header before ingest begins. This differs from a portable
archive's file digest.

Version 2 preserves the canonical parameters of allowlisted analysis,
certificate, resolution and target-specific compilation queries and
their dependency traces. Cap each extended parameter value at 256 KiB
encoded. Original builtins still require null parameters. A valid
signature alone cannot add an arbitrary query, launch a worker, import
a live adapter observation or change policy. The receiver uses its own
registered versions, environments, graph observations and policy.
Ingestion alone establishes no cache hit. Only matching dependencies
permit reuse, and recomputed observations stay distinct from reused
ones. No new query identity, storage schema or transport is needed.

## Operations

Verify the producer locally, then export with the same operator policy.
Lookup-only export cannot run missing analyses. It signs the current
selected observations and their validated dependencies. This can include
models, predicates, profiles, fixtures, program data, proof bodies and
executable bytes in cleartext. Use a private transfer directory and
provision the producer pin independently. Authority to supply code and
evidence remains the substantial trust assumption from RFC 0008. An
importing store cannot use its results to issue another signed cache.
Use a separate producer store for independent builds.

[The integration test](../../tests/Integration/evidence_exchange.py)
transfers an application with a pinned specification, certificate,
bounded model checks and device validation to an independent store.
It checks a mismatched snapshot, idempotent import, changed analysis
requests, prohibition on re-export and comparison to fresh execution.
[Unit tests](../../tests/Unit/CacheTest.cpp) also reject unlisted
queries and unexpected parameters in nested traces.
