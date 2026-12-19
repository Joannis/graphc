# RFC 0113 — Export proof coverage and witnessed operations

## Decision

`stdlib.coverage` reports `graphc.coverage/1` for the selected snapshot
or draft. The denominator is one row per public package export, including
old releases with no semantic descriptors. Include direct packages by
default. Local semantic proposals count once per function, even when
several strategies reference that function. Only tests belonging to the
package count for an export and only its exact published contract pins
count as specifications. For a local binding, use its declared evidence
edges. An unrelated application assertion cannot improve these numbers.

A function `root` selects the static implementation closure, including
transitive package calls, even inside branches. It does not expose
private functions as exports. The inventory includes possible calls,
not dynamic frequencies. An explicit `include_transitive` selects all
installed releases. Filter using `package`, subject `id` or `capability`
key. Counts describe the selection before `gap` filtering and pagination.
Rows identify revisions, evidence keys, artifacts and assumptions.
`verbose` adds per-test results and a map of proposed policy pins for
proved contracts without known failures. Review pins before use. The tool
does not approve or change a policy.

Use the existing read-only evidence engine in the launch environment.
An absent, invalidated or uncacheable record contributes no proof.
`verify:true` runs ordinary contract queries for up to 256 distinct
statements across the selection. Test results are read only in either
mode. Evaluation counts come from the normal query engine. No new
persistent cache, proof verdict or verification identity is introduced.

* `specified` counts exports declaring at least one pinned contract.
* `proven` requires nonempty contracts and a reusable proof for every
  published statement. `tested` similarly requires at least one test
  and current passing evidence for every attached test.
* `refuted` counts exports with a failed test or disproved contract.
  Tests and proofs can concern different properties. Inspect both.
* `restricted_domain`, `safety_only` and `external` expose nonliteral
  true preconditions, exclusively literal true postconditions and
  declared external operations. These are syntactic indicators. Coverage
  measures neither adequacy nor the strength of the properties. An
  external assumption remains a trust boundary.

## Releases

Keep historical artifacts and their verification requirements pinned.
Version 2.4.0 adds two extrema witnesses. The inductive invariant relates
the returned index to an actual input element and every element seen.
The scalar minimum and maximum guarantees state directional bounds and
the singleton value. Selection requiring a witness should use the index.
For search, a found index must match and every earlier element differs.
The sentinel proves absence. A positive sortedness check implies adjacent
order for the entire input. The negative direction is constrained only
on the empty and singleton cases.

Duration conversions check the exact signed representable interval before
multiplication. Their domain and result are pinned independently of the
implementation. The testing package is rebuilt against the stronger
collection descriptor because its assertion imports that descriptor.
Earlier releases retain their original resolution inputs. No verifier
accepts a mismatching import or edits an existing lock implicitly.

## Validation

`api.proof_coverage` exercises draft invalidation, refutation, inspection
without execution, batching, pagination and warm versus uncached evidence.
The semantic and standard library acceptance suites check inventory,
immutable release identities, differential inputs and both signed
overflow boundaries. A local checked application audits only its reachable
package exports and replays its existing verification work.
