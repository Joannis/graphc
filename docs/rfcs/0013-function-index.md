# RFC 0013 — Whole-program validation summaries

Schema 5 adds a local `result_index` table. Built-in queries can opt into a
specific, versioned summary with complete coverage of their input model. Custom
queries continue to validate their recorded reads. The built-in type checker
needs only function bindings. A successful check depends on the local revision
and the kind, ABI and effects of each direct call target. A successful check
also establishes that every such target is a function and the declared edges
exactly match the calls. Tests, contracts and proof nodes cannot satisfy a call.

## Identity and reuse

Use `node-set` for the node kind's canonical name bytes followed by its sorted
UUID and revision pairs, in the same fixed-width format as RFC 0002. A paged
snapshot can stream these directly from the manifest. The program identity
for this summary is the function node set. A changed test, contract or comment
leaves this identity intact.

The `index` digest covers GCV1
`[1, name, modelVersion, [stage, version, environment], ...]` with the registered
query definitions in declared order. The `index-key` hashes the concatenated
hex recipe and program digests. The `index-checksum` covers the hex key followed
by the hex `index-value` digest of the result. Refuse conflicting publications.
These checksums detect corruption within the trusted local store.

The version 1 `types` recipe covers `type_check`. Publish the exact bytes
`checked` only after all required function checks have succeeded and are reusable.
For graphs of at least 1,024 nodes, use a matching summary to account for every
function. With a matching summary for the immediate parent or the base of a
draft, perform the following steps.

1. Find the changed bindings. Check every new or revised function.
2. When a function's ABI, effects or kind change, include its direct callers.
   Reference validation already forbids unchanged callers of a deleted node.
   Further callers depend on declared signatures. No signatures are inferred.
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
