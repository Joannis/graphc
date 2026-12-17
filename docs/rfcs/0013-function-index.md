# RFC 0013 — Whole-program validation summaries

Schema 5 adds a local `result_index` table. Built-in queries can opt into a
specific, versioned summary with complete coverage of their input model. Custom
queries continue to validate their recorded reads.
[RFC 0032](0032-typed-constants.md) extends the original function-only
model with typed constants. A successful check depends on the local revision,
the kind, ABI and effects of each direct call target, and the complete revision
of each constant read. [RFC 0036](0036-shared-layouts.md) adds shared types
used by the function and the signatures of direct callees. It also establishes the target kinds and exact edges
for all calls and reads. Tests, contracts and proof nodes cannot satisfy a call.

[RFC 0041](0041-assertion-helpers.md#local-enumeration) replaces the
original success marker with the exact set of functions that contain
both calls and assertions. This permits efficient assertion review on
large snapshots. Type and object coverage have separate recipes.

## Identity and reuse

Use `node-set` for the node kind's canonical name bytes followed by its sorted
UUID and revision pairs, in the same fixed-width format as RFC 0002. A paged
snapshot can stream these directly from the manifest. The program identity
for model 3 includes the function, constant and type node sets as specified in
[RFC 0036](0036-shared-layouts.md). A changed test, contract or comment
leaves this identity intact.

The `index` digest covers GCV1
`[1, name, modelVersion, [stage, version, environment], ...]` with the registered
query definitions in declared order. The `index-key` hashes the concatenated
hex recipe and program digests. The `index-checksum` covers the hex key followed
by the hex `index-value` digest of the result. Refuse conflicting publications.
These checksums detect corruption within the trusted local store.

The version 3 `types` recipe covers `type_layout` and `type_check`. Publish the exact bytes
`checked` only after all required function checks have succeeded and are reusable.
For graphs of at least 1,024 nodes, use a matching summary to account for every
function. With a matching summary for the immediate parent or the base of a
draft, perform the following steps.

1. Find the changed bindings. Check every new or revised function.
2. When a function's ABI, effects or kind change, include its direct callers.
   Reference validation already forbids unchanged callers of a deleted node.
   Further callers depend on declared signatures. No signatures are inferred.
   Include direct readers of every changed constant and shared type. For
   types used in signatures, include the readers' direct callers too.
3. Run ordinary red-green validation for the selected functions. Carry forward
   exactly the remaining function count. If the parent has no matching summary,
   select all functions for ordinary validation.

An unsuccessful check never creates a summary. Re-evaluate policy coverage and
every test, proof and contract through the normal query engine regardless of the
type summary. Release still requires reproduction evidence for every function.
Count carried checks separately as `type_checks_carried`. They are neither query
executions nor individual trace hits.

## Trust and evolution

The summary is local and is excluded from signed cache import and export.
Lookup-only validation for signing always visits individual query records.
`--no-cache` bypasses summaries completely. Offline `cache clear --all` drops
them together with the underlying query records, including any results derived
from an imported worker. Graph mutations cannot submit an index entry.

A new kind of read in a built-in pipeline requires revisiting this model.
For example, resolving a type node or inlining another body would require
tracking additional inputs. Disable the corresponding summary until its
dependencies are covered and its recipe has changed.

## Object catalog

The version 3 `objects` recipe covers `type_layout`, `type_check`, `mlir`, `llvm_ir` and
`compile`, including each definition's version and target environment. Separate
compilation uses the same direct reads as typing. Inlining and LTO are disabled.
A whole-program build can retain the object identity and size of each unchanged
function. A selected root still uses ordinary unit queries for its call closure.

The catalog stores GCV1 `[1,unitCount,[pageBlobDigest,...]]` in the local
index. Each page contains at most 1,024 sorted entries. Each entry concatenates
16 bytes of UUID, 32 bytes of object digest and an unsigned big-endian 64-bit
object size. Only the last page may be short. Store pages as ordinary
content-addressed blobs atomically with the directory. Reuse unchanged pages.
Validate checksums, lengths, ordering and complete UUID coverage before use.

`graph.compile` and `graphc build` without export need object identities and
sizes. A catalog lookup does not read object bytes. Materialization such as
`--out` reads each object and checks its length and digest. A successful
digest-only lookup is therefore not a physical integrity scan. Surface
`objects_carried` separately. The RFC 0009 object-set digest is unchanged.
