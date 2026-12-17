# RFC 0041 — Protect helpers that control assertions

Inline guards are part of the specification. Previously, an implementation
editor could leave `["assert", ["call", check, ["arg", 0]], value]`
unchanged and replace the body of `check` with `true`. Protecting just
the expression and its lexical context missed this edit.

## Rule

The existing [assertion check](0005-evidence.md) covers the operand
path, predicate and enclosing control expressions. Also require specification
authority to edit an implementation that can contribute to one of these
expressions in the base view.

- Protect calls in the predicate of each assertion.
- Protect calls in the condition of an `if` when a branch contains an assertion.
  Apply the same rule to a `let` initializer and its guarded body.
- For a guard in a `fold` step, protect calls anywhere in the fold. A
  previous step can change the next iteration's state and guard value.
- Follow the implementations used by those calls, including indirect
  calls and cycles. Labels and literal data never supply call targets.
  Existing constant and type revisions already require specification access.

This rule is conservative. A helper rewrite can require approval even
when it preserves all observable behavior. A helper used only to compute
the returned value of an assertion remains editable. The rule does not
require that any particular entry, function or branch execute. Use
independent test or contract obligations for required behavior.

## Analysis

Start with the edited functions in the old snapshot. Walk incoming
implementation edges breadth first, visiting each possible caller once.
Scan the source operands of those callers for the protected call sites.
Then walk forward from those call targets, intersecting with the first
set. Require review for every edited function reached this way.

The walk uses the same fixed depth bound as execution. An entry receives
a budget of 256. Every call subtracts one and a callee at zero fails
before evaluating its body. Therefore a predicate can observe at most
255 nested function bodies on any path. Shortening a path requires editing
a nearer caller. A future change to call semantics must revisit this bound.

Evaluate against the pre-edit view at staging, including merges, and
against the original base at publication. Display `assertion_dependency`
and `possible_weakening` on affected helper rows in previews and diffs.
Specification approval in one process or on a separate branch does not
grant a less privileged session authority to adopt a change.

This is an authoring policy check. It changes no node encoding, compiled
object, SMT statement or evidence key. The low-level C++ graph store still
requires a trusted client.

## Local enumeration

In a verified program with a widely used function, walking its callers
can inspect nearly the entire program. A successful whole-program type
check already establishes both the expression grammar and the exact
outgoing calls. Record each function containing at least one assertion
and at least one call. This is a conservative list of possible subjects.
Determine which calls control assertions from their actual expressions
during the edit.

The local `types` summary uses recipe 6 and the function, constant and type
set digests from [RFC 0036](0036-shared-layouts.md). Its value starts
with the four ASCII bytes `GCT1`, followed by sorted, unique 16-byte UUIDs
of the candidate functions. Empty coverage after the tag means no helper
can supply an assertion. Incremental publication removes deleted functions
from the parent list and updates membership for every rechecked function.
Reaching the same snapshot by a different path yields the same list.

The session checks for a summary of the exact **pre-edit** inputs. If
present, it scans only the listed functions for protected calls and then
walks forward to their transitive implementations. Without an exact match
it falls back to the reverse search above. Native authorization without a
store and sessions with `--no-cache` always take the latter path. Both paths
use the same depth budget and typed operand traversal. Invalid checksums or
malformed lists fail closed.

The index is local to the trusted database. No agent operation can provide
a summary. Cache import and export never transmit summaries. Signing still
checks individual query records. The query recipe changes without changing
graph encodings, the SQLite schema, the worker protocol or the object ABI.
