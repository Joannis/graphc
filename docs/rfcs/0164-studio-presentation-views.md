# RFC 0164 — Revision-bound Studio presentation

Each browser tab registers an ephemeral view identity with Studio. The browser
continues to own the current selection and to acknowledge commands. A
presentation client reads `studio.state`, then supplies its `view_id` and
`version` to `studio.show`. With a single tab, existing clients can omit these
fields after reading state. With multiple tabs, callers must choose a view
explicitly. Disconnects expire after ten seconds. An acknowledgement must come
from the chosen view and report the same graph revision. Presentation commands
never stage, verify or commit graph changes.

Studio obtains engineering budget observations from the same pinned graph
view as the Inspector. An observation can be available, missing or stale.
The comparison dialog explicitly profiles a chosen baseline and a candidate
on the same inputs through the worker and displays the returned timings and
comparison status. Timing evidence never grants review or publication
authority. No graph, query or journal format changes.

Rollback returns Studio to its prior presentation protocol. Saved graph
revisions, budgets, experiments and typed evidence remain in their normal
GraphC storage.
