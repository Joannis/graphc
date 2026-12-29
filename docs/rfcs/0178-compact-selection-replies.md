# RFC 0178 — Compact capability selection replies

The compact capability request for `graph.workflow` gains an opt-in
`reply: "selection/1"` field for the `discover` and `implement` intents.
The successful reuse response has four fields:

- `status: "reused"`.
- `id`, the canonical function UUID accepted directly in a call expression.
- `revision`, the exact 32-byte function revision encoded as 43 Base64url
  characters without padding. A client can decode it to lowercase hex
  for `if_revision` when pinning the target of an inline refactor.
- `evidence`, the existing evidence scope (`known_answers`,
  `checked_contract` or `library_match_and_examples`).

The response applies to the committed snapshot or draft and revision
supplied by the request. That view pins the validated package lock and
the selection's transitive dependencies. The launch policy is the
session default when omitted. A different launch policy is carried in
`launch_policy` with `policy_digest` for a custom policy. Preserve the
request's view when building with the selection. The UUID and view are
also bounded references for optional detail via `graph.query` and
`stdlib.describe` or `stdlib.get_evidence`.

The server runs the ordinary capability matcher, checks the same
examples and permissions and projects only the final successful reuse
result. Ambiguity, failure, missing input and proposed edits retain the
`graphc.workflow/1` layout. Preview digests and tests still go through
the ordinary review and staging tools. A request without `reply` retains
its existing response layout, including optional near misses and echoed
view details. The opt-in changes neither graph identities nor compile,
query, evidence, package, review or storage versions.

The benchmark pairs the text and byte Base64 encoders and signed
minimum across response formats. Each selection is consumed directly
in a local draft edit, executed against the known answer and discarded.
Token counts describe the scripted stdio conversation.
