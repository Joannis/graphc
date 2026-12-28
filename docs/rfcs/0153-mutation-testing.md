# RFC 0153 — Mutation testing and regression test generation

`graph.mutation_test` evaluates a selected local function on a committed view
or a transaction draft. Verification, graph commits and native application and package
authoring checks also give mutation feedback by default after successful
ordinary verification.

## Automatic checks

Check up to four changed local functions in UUID order, with up to four
candidates and one regression suggestion per function. Compare a draft with
its base and a committed view with its first parent. A targeted
`graph.verify` request checks the selected function. Application authoring
compares the elaborated graph with the project store. Package workspaces check
local source functions in changed or explicitly selected members and share the
four-function budget across the workspace. Report the other changed
functions in `remaining`, and use the explicit operation for deeper coverage.
Automatic checks allow up to 16 affected tests per function and cap each
solver call at 250 ms, subject to the launcher's lower limit.

The `mutation_testing` report is advisory evidence about the suite. Commit and
verification status still depend on the declared obligations and launch
policy. Proposed tests go through normal authoring and review.
Set `mutation_testing: false` on a verification, commit, or application
verification request, or launch the CLI or MCP server with
`--no-mutation-testing`. The explicit operation remains available.

## Search

Use a pure function with inline values and a matching native test worker.
Enumerate single-expression replacements with the same typed grammar as
[repair](0115-counterexample-guided-repair.md). Use a path or expression UUID
to focus on a subtree. Mutations can change a comparison, arithmetic or
Boolean operator, a literal, a same-typed argument, or the order of branches.
Each trial changes the function on a detached graph. The bounds are 32 KiB of
body, 512 candidates per focus and 128 tests on the function and its transitive
callers. Each call examines up to 16 candidates by default and up to 64 by
request. `next_offset` resumes the same candidate enumeration on the same view
and focus. `grammar_truncated` indicates candidates beyond the enumeration limit.

The baseline suite must pass before starting trials. The result records the
original revision, snapshot digest and outcome of each inspected mutation.

| Status | Meaning |
| --- | --- |
| `killed` | An existing test failed on the mutant. |
| `survived` | The existing tests passed and the comparison found a difference, or a proposed test already demonstrated the difference. |
| `equivalent` | The canonical revision is identical or equivalence was proved on the selected domain. |
| `inconclusive` | A test or comparison did not settle the outcome. |
| `rejected` | Graph construction or checking raised the reported diagnostic. |

`request.requires` can restrict equivalence comparisons and witness generation
to an explicit typed input domain. The existing suite still runs as declared.
The counts describe the inspected mutations and selected tests.

## Regression tests

With `request.generate`, use concrete canonical equivalence witnesses whose
original outcome is a successful return. Replay the proposed unit test on both
views through the ordinary verification worker. Offer it only after observing
a pass on the original and a failure on the mutant. Include up to four tests
by default and up to eight by request. Additional mutants can be caught by an
already proposed test. `generated_kills` counts these mutants separately from
those caught by existing tests. The witness and its expected return must fit
within a 4 KiB test identity. Unsupported witnesses remain in the report.

Expected results characterize the original implementation. A passing generated
test provides evidence of the observed behavior. Review it against the intended
behavior before committing, since it can also capture an existing bug.

Return stable test identities derived from the subject, arguments and expected
result. With `stage: true`, require a transaction and stage those same test
creations through `graph.batch`. The regular draft checks and publication
policy apply. Mutant bodies never become draft edits or committed revisions.

All native execution follows the existing isolated worker path. Automatic
checks use an in-memory cache for each report. Explicit mutation testing uses
the launcher's cache configuration and reports execution separately from
cache reuse. Both use existing query identities and graph encodings.
