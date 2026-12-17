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
