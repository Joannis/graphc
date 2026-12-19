# RFC 0095 — Information flow across classified exports

Status: implemented.

The checked application engine already propagates labels through helper
calls and enforces native operation pins. Extend that same analysis to
ordinary GraphC module and package exports. A workspace export may supply
the following field next to its target.

```json
{
  "classification": {
    "format": "graphc.classification/1",
    "params": [{"labels":["Private"]}],
    "result": {"labels":["Private"]}
  }
}
```

Marks are empty objects or sorted unique label lists of up to 16 identifiers.
Optionally supply `input_labels` for functions with byte input. Every alias of
a target in one module must agree. Classified modules use `graphc.exports/2`.
The original encoding remains canonical for every unclassified module.
Existing export identity, package import hashes, upgrade checks and
specification-edit protection cover the declaration. Workspace builds check
self-contained classified exports before packing. Native protocols also need
the consumer's actual operation and resource contracts.

## Checking and authority

Project only the declarations reachable from the selected entry using
validated installation receipts and local export modules. Apply them at
every call to the stable target, including calls within other packages.
Each incoming classification must be allowed by the corresponding parameter.
Add its declared marks when checking the callee. Require all labels derived
from the body to fit the result mark. Return at least the declared result
labels to the caller, even for constants. A public result annotation cannot
clear an inferred label. Merge classifications on the shared byte input
before checking any reads. For service state, require labels authorized
on the result to be accepted on the next step's state argument.

A source application still supplies `graphc.obligations/1`. Reaching a
classified export requires a checked application. The derived policy adds
`classifications` keyed by function UUID, recording the export and declaration,
and uses `graphc.obligations/2` and digest domain `obligations/2`. Revalidate
these pins at native linking. Disable native transcripts for classified
policies. Only explicit native `clears` rules can declassify a dependency.
Expose those trusted declarations in the report. Provider behavior, caller
authorization, termination, timing and side channels remain outside this
check, as in [RFC 0072](0072-application-obligations.md). A raw graph
debugging session has access to source values. This analysis does not
sandbox an operator who can read the application database.

## Reuse

A new `classification_scope` query identifies the callees of a checked
function. Include only relevant pins in its existing `obligation_summary`
inputs. A change to a sibling export can leave its helper's summary intact.
The direct walk uses the same rules and supplies original error locations.
For pure folds without a pending Result, ascend the accumulator label set
to a fixed point, retaining the zero-trip seed and count dependencies.
Recheck the step after growth, including sinks that may observe a label on
a later iteration. Unresolved mutable flows and budget exhaustion still
fail closed.
