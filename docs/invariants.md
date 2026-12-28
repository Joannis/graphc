# GraphC invariants

- A UUID identifies an entity across edits. A digest identifies immutable canonical content.
  A snapshot contains at most one binding per UUID. References resolve inside that snapshot.
- Expand structured blocks into canonical scoped expressions. Evaluate each
  acquisition and scrutinee once. Route checked exits through the enclosing
  epilogues in reverse order. Resolve inferred signatures before accepting
  a draft. Inference never grants external access.
- An expression UUID belongs to one source occurrence within a function. Resolve
  selectors in the pinned view. Keep occurrence IDs out of revision, compiler
  and evidence identities. A missing ID must never fall back to a path.
- Match structural patterns only in source expression positions. Resolve each
  refactoring step against one immutable view. Preserve lexical bindings and
  argument evaluation order during inlining, extraction and signature migration.
  Keep the entire plan on a private fork until validation succeeds.
- Reachability for deletion must retain public targets, obligations, policy
  roots and every reference from a retained binding. Report transitive impact
  independently of which objects or evidence happen to be cached.
- A merge requires a unique best common ancestor. Stage bindings and source
  parents together. Ambiguous changes and failed checks leave both untouched.
  A [reviewed merge](rfcs/0161-agent-coordination.md) pins the staged bindings,
  launch policy and source branch head through publication. Check function
  claim fences again in the same writer transaction as the branch head.
- Hash inputs have explicit domains and versions. Sort unordered collections and preserve
  order where it carries semantics. Keep paths, timestamps, allocation order and comments
  out of semantic identities.
- A batch review pins its source view, branch, operations, resulting semantics
  and touched binding data, including expression IDs. Resolve batch names only
  in node UUID positions and pin the entire mapping when reviewing a named batch.
  Always recheck permission, policy and the branch head at their normal boundaries.
  A review digest grants no authority.
- A transaction can only advance the branch head it observed. Failed writes leave the
  previous head readable. Old snapshots retain their original resolution.
- Under [proof-gated editing](rfcs/0158-proof-gated-edits.md), check attached
  proofs on the exact candidate fork before replacing the draft. Inconclusive
  proofs or cancelled checks leave the draft and its merge parents untouched.
- A portable component resolves dependencies within its own binding set.
  Never fill gaps from the destination. Composition cannot overwrite a
  local UUID. A draft cannot gain signing authority by projecting a subset.
- Package selection requires a closed, acyclic lock with one immutable
  release per name. Verify the bytes and public imports of each library.
  Keep the lock and all its bindings in one graph transaction. Recheck
  application policy and prove equivalence of affected existing exports
  across both complete dependency graphs before permitting an upgrade.
- Build [workspace members](rfcs/0064-package-workspaces.md) on detached
  graphs. Check each release and the combined dependency closure before
  selecting a catalog. Bind a source review to the actual input bytes,
  launch policy and proposed solution. Preserve the selected catalog
  after failed checks. Keep adapter compilation an explicit host action.
  Workspace edits never bypass installation or upgrade gates.
- Resolve [application projects](rfcs/0065-application-projects.md) from
  their declared local entry and public direct imports. Preserve locked
  dependencies and reject independent store edits. Publish only verified
  sources. Check adapter approval separately from graph review. A service
  action returned by an agent run carries no authority to open a socket.
- A package cannot choose a registry or grant itself host services. Source
  trust belongs to the launcher. Keep remote fetch separate from sessions,
  verification and graph execution.
- Validate [typed native options](rfcs/0066-typed-native-options.md)
  before dispatch. Preserve the path rule for plain option labels. No
  graph argument, DNS response or replay can grant a live destination.
- A [forwarding package](rfcs/0067-forwarded-native-contracts.md) may
  inherit only a direct native provider's exact contract. Reject native
  sites in the wrapper. Check the original provider at every link site.
- Resolve an inferred store and local catalog within one trusted project.
  Refuse ambiguous paths and never infer grants, policy or editing privileges.
  A new `graphc init` installation must derive its catalog from bundled recipes
  and pass the ordinary package verification and publication gates.
- A semantic library name can retrieve candidates. Require typed implication
  for requested guarantees and a checked bound for each hard resource limit.
  Keep assumptions, provable properties, estimates and observations distinct.
- Replay the exact selected implementations, ordered calls, policy, target
  and evidence of a resolved program. A new alternative must not influence
  an existing selection. Reject stale pins before lowering or execution.
- Resolve each dataflow source in the preceding lexical scope. Preserve
  the order and guards of individual calls, including repeated uses of
  the same implementation. Keep the [selected result](rfcs/0075-scheduled-results.md)
  live through cleanup and charge every later call. Establish every reached precondition from the
  entry domain and existing proofs. Never assume a stage's domain globally.
- For [checked composition](rfcs/0078-checked-composition.md), branch before
  unwrapping. Run registered cleanup once on normal exits, in reverse order.
  Keep the first error. Recheck the selected policy and all operation pins.
- Transfer a generic theorem only through a checked element embedding.
  Keep element roles separate from indices and literals. Recheck the
  specialized signature, exact body, formula, invariant and domain.
  A successful example cannot authorize a parameter substitution.
- Charge argument imports once, keep live owners across calls and check
  size guards, per-call bounds and aggregate limits on the actual wrapper.
  Leave unmodeled work and arithmetic overflow unresolved. A static graph
  step is not a bound on native instructions or elapsed time.
- Rebind [obligation summaries](rfcs/0080-obligation-summaries.md) to
  the actual aliases and shared state at each call. Charge every use,
  preserve exclusive loans and recheck whole-program budgets even when
  dependent summaries stay unchanged. Charge the same [expanded visits](rfcs/0148-obligation-visit-budgets.md)
  for cached and direct walks, including repeated loop traversals.
- A reusable result is justified by all relevant reads, environment, toolchain and options.
  When the set of inputs is uncertain, recompute or reject the operation.
- Share [overlapping verification](rfcs/0157-mcp-verification-cohorts.md)
  only for a pure immutable snapshot under identical settings. Account for
  verification work on the request that performed it. Keep MCP task handles
  scoped to their stdio connection and cancellation scoped to the matching call.
- Follow every by-value layout declaration to its leaves. Validate the exact
  direct edges and reject cycles and overlarge expanded types.
- Shared layout edges in a function signature affect its callers even when
  that function's own revision is unchanged. Check the expanded interface
  for calls, verification, worker frames and exported object declarations.
- Preserve the declared numeric type even for equal-width frames. A word's
  signedness and precision affect arithmetic, guards and proof obligations.
  Integer extensions, floating-point zeros and unused slots must be canonical.
- Count string elements by Unicode scalar. A sequence's runtime length must
  fit its capacity. Never index the unused tail or expose stale elements.
  Check the same bounds, padding and active values in execution and proof.
- Require exhaustive [variant matches](rfcs/0082-variants.md) against the
  resolved type. Every child follows its parent in preorder. Validate
  positive spans, case fields and padding. Preserve only the selected
  subtree when projecting a recursive child.
- Each allocation has one owner. Transfer it once or release it when its
  scope ends. A view keeps its source live and excludes writes. An
  exclusive loan suspends the owner's access until the loan ends. Check
  branches, loop back edges and the entire operand list of each call.
- Keep collection contents out of the flat frame. Tickets are private to
  one arena. Validate type, liveness and range before access, including
  after relocation. Never accept addresses or tickets from graph data.
  Import and export only checked contents across the process boundary.
- An owned field or item is an edge in a forest. Moving into a parent
  transfers that edge. Child loans protect every ancestor and may never
  change an indexed key. Release all descendants, including replaced rows
  and children consumed by a failed fallible write. A dense table entry
  can only lend a view. Transfer recursive contents without tickets.
- A stream activation can keep only its owned state across pages. Refill
  input and reset output only after all transient loans have ended.
  Check the implementation stamp, page sequence, sizes, aggregate limits,
  EOF and final receipt before making any staged output available.
- Charge descriptors, all reserved slots and hash buckets before growth.
  A failed growth leaves the collection intact. Reset the arena per case.
  Include the budget in execution evidence and publish accounting only
  with a complete successful reply.
- Symbolic views retain their backing array through nested slices, calls
  and output. Never treat mutable storage as an immutable call summary.
  Membership and iteration must agree on unique keys. Include inverse
  lookup constraints in the precondition domain, bound them to their
  theorem's index and complete unobserved table entries before replay.
  An allocation proof quantifies over the budget of a fresh, empty
  arena. Keep it out of call summaries and equivalence assumptions.
  For explicit `arena_calls`, evaluate the closed body in the caller's
  live symbolic arena and output prefix at each reached call. Recheck
  the body even when its fresh-entry contract stays unchanged.
  Check reservation before multiplication. Preserve guard order, atomic
  failed growth and earlier contents at bulk copies and emissions.
  Reject proof requests outside the modeled operations.
- Storage congruence must preserve every ownership transfer, allocation,
  mutation, release and emission in order. Prove scalar substitutions for
  all free inputs including distinct local and argument bindings. Never
  substitute a writer based on a proof from an empty output prefix alone.
- Resolve every typed constant against its declared type, including unused data.
  A cached list of declarations only selects roots. Check each record before signing.
  Every constant read tracks its resolved value in the selected snapshot. Carrying
  function checks and objects across a data edit requires accounting for all direct
  readers. Expected results in predicates must remain independent of that data.
- Match the full compilation target for LLVM IR, objects and test observations.
  Cross-compilation cannot turn a host test pass into foreign-target evidence.
- A cached test pass is empirical evidence for its inputs. Only the formal verifier may
  report a proof, scoped to a property and assumptions. Inconclusive states fail closed.
- Equivalence uses identical canonical inputs, equal resolved signatures,
  the first guard reason and successful return and output bytes. Check both
  transitive closures. A callee counterexample need not refute its caller.
  Never lift a writer's empty-buffer proof through an arbitrary output prefix.
- Verify every premise. Cover each reachable call and apply only guarantees
  whose preconditions hold there. Specialize a callee's bound proof index
  without substituting into caller paths or checkpoints. Abstract models
  cannot establish a concrete difference.
- A [guarantee projection](rfcs/0079-guarantee-projections.md) proves
  implication from established statements about the same pure function.
  Preserve its actual call depth. Recheck all underlying evidence before
  reusing a dependent proof.
- Pin the requested equivalence scope to the refactoring review and recheck
  it before staging. A restricted standalone proof cannot authorize a rewrite.
- A loop invariant must hold at initialization and after every valid step. Constrain
  hypothetical states only on the paths that use them. A false invariant cannot
  hide an earlier guard failure or its own failed initialization.
- A proof index is one arbitrary word, independent of the executable inputs. Never
  restrict the precondition with it. When checking cases separately, establish
  every case before reporting success.
- Specification authority covers assertion predicates, controlling expressions
  and reachable implementations that supply their values. Check the original
  graph at publication, even after several individually authorized edits.
- Specification changes require separate authority. Attaching or editing a test must
  never change the compiled semantics of its subject.
- A publication policy comes from the launcher. Always check its required revisions
  on the selected snapshot, even after importing signed evidence. When reproduction
  is required, compare every emitted or executed object against its checked digest.
- For a [native build receipt](rfcs/0169-reproducible-native-builds.md), require a
  lockfile and rebuild with the query cache disabled. Derive link pins from the
  bytes actually staged for linking. Compare the receipt before publishing a
  verified result. A receipt grants no authority to link adapters or execute code.
- Display names are metadata. A protected entry resolves through the checked
  export table of a pinned snapshot. Reject duplicate bindings and stale guarantees.
  A matching public interface does not certify the implementation.
- An input-reading call receives only the explicitly supplied, immutable bytes. Test
  fixtures belong to the obligation identity. Validate the ordered bytes and each use's
  digest pin, including separate input and expected output pins on the same root.
  ABI changes include effect declarations.
- A writer appends only within its declared output capability. Commit no partial
  output to the worker channel on failure. Charge caller capacity for every callee
  slice. A fresh verification context must never assume arbitrary space remains.
  Treat static text as one immutable UTF-8 payload. Reserve the entire span
  before copying. Preserve every byte, including zeros, through lowering,
  equivalence checks and proof. Include the literal in the subject revision.
- External calls require matching declarations through the call chain. Only
  the launcher supplies live grants. Validate the call site, signature and
  arguments before dispatch. Keep provider commands and credentials out of
  graph payloads, artifacts and worker messages.
- For [buffered calls](rfcs/0063-bounded-native-transfers.md), hold every
  input loan through the last operand and the dispatch. Send only the
  selected slice and its validated byte length. Never transmit a private
  descriptor or accept a provider-supplied owner. Check byte budgets,
  encoding and alignment before importing a fresh, charged result.
- [Inline native wrappers](rfcs/0143-inline-native-wrappers.md) preserve
  call depth, source sites, ownership, permissions and argument order.
  Rebuild every inlined copy on a body change. Bind raw dispatches to
  the reviewed wrapper in the package and at the final link. Recheck
  [native imports](rfcs/0147-native-import-coverage.md) on the actual object
  before accepting a checked provider, even for an otherwise cached build.
- [Check fallible calls](rfcs/0145-required-failure-handling.md) before
  accepting a function. Handle or propagate each observation on every path.
  A test of one call cannot authorize projection from another. Preserve
  the failure convention through composition and recheck consumers when
  it changes.
- A [native package](rfcs/0060-native-package-bindings.md) can declare
  requirements but cannot select an object, linker argument or grant.
  Bind each external site to its package owner. Recheck release pins,
  adapter bytes, target and operation limits on every link. Never load
  adapters in authoring or verification. Validate tokens against the live
  invocation, provider and resource kind before dereferencing an object.
- A verification query can only replay a complete typed recording. Include
  it in the test identity and reject a mismatch without calling a provider.
  Never cache a live response or publish partial results after an error.
  A provider may already have performed irreversible work.
- Socket actions are inert data until a [standalone service](rfcs/0057-tcp-services.md)
  checks the launch grant, action, handle lifetime and deadline. Keep
  descriptors out of graph steps. Discard failed steps' state and output.
  Never retry a transmitted prefix on a different peer. Preserve only
  checked state values between invocations, never loans or arena tickets.
- A [pure task group](rfcs/0081-structured-task-groups.md) has exactly
  one typed expansion and one join. Only the coordinator may publish a
  complete value after successful child exit. Keep generated code in
  isolated children and preserve filtered execution on Linux. Discard
  speculative work after the earliest declared failure. Reap all
  children on every return path, including cancellation and timeout.
  Bind the schedule to execution evidence and artifacts. Do not infer
  host resource or timing bounds from a value proof.
- Keep [live state](rfcs/0121-durable-live-state.md) in a separate
  operator-granted journal. Verify recovered code and state. Commit
  the new state and receipt with a single head comparison before exposing
  an action. A recovered receipt is never an execution.
- Bind every live socket to one [task](rfcs/0059-service-scheduling.md).
  Retire each worker before recycling its reply. Serialize shared updates,
  isolate private state and charge pending payloads before publication.
  Cancellation must reap workers and discard incomplete replies.
- Bind a [transport](rfcs/0061-service-transports.md) to a pinned package
  and a distinct launch grant. Count negotiation toward admission and the
  peer deadline. Emit `accepted` only after successful negotiation. Preserve
  the operation and unsent bytes across readiness changes. A truncated
  stream is a disconnect. Release the transport once before its socket.
  Keep launch paths out of graph state, receipts and replay data.
- Treat graph payloads and serialized inputs as untrusted. Keep native execution out of
  privileged authoring processes. Document the limits of any execution isolation.

## Language and execution

- Treat a [variant](rfcs/0082-variants.md) as one canonical value. Validate
  tags, subtree lengths, child order and zero padding before consuming it.
  Cover every case and evaluate only the selected arm. A closure carries
  ordinary typed captures and an approved alternative, never a code address.
- Keep the source, binding, law and fallback dependencies of a specialization
  visible to verification. Recheck [implementation pins](rfcs/0103-analysis-resolutions.md)
  before using any role in a model. A stable derivative entry can change
  its body and evidence. Reestablish the generated graph after source edits.
- Preserve guard order, branch selection and floating precision in forward
  and reverse sweeps. A path derivative gives no differentiability guarantee
  at a branch boundary.
- Keep native and Metal execution in workers. Match every required reference
  word before returning a checked device batch. An observed match or a
  measured speedup applies to that workload. Establish functional
  equivalence independently before selecting a profiled alternative.
- Keep [vendor accelerator](rfcs/0167-vendor-accelerators.md) libraries in
  standalone device workers. Before returning a result, match the backend
  and worker stamp, validate the entire reply and compare every lane with
  a CPU worker. A missing device or failed comparison rejects the batch.
- At [reload](rfcs/0090-live.md), check the generation, event sequence,
  candidate policy and any migration before switching. Preserve the active
  version and state on failure. Never transfer descriptors, leases or loans.

## Verification scope

- Check contract adequacy independently of implementation correctness.
  Prove inferred properties before relying on them. A translation result
  covers its identified LLVM IR, target and domain. Use the
  [arithmetic relaxation](rfcs/0150-solver-portability.md) only to rule
  out disagreement. Check possible mismatches with the exact encoding
  before reporting a counterexample.
- Bind model evidence to the executable closures, event alphabet, fairness,
  atomicity and delivery assumptions in force. Distinguish a closed state
  space from an exhausted exploration budget. Report a counterexample
  with the observations needed to replay it.
- Treat launcher [analysis rules](rfcs/0102-analysis-policy.md) and reviewed
  reference closures as independent inputs to publication. Recheck each
  required result against the selected snapshot.
- For a [portable proof](rfcs/0098-certificates.md), obtain the expected
  theorem digest independently. Reconstruct the claim and check every
  required rule against its typed domain. Proof validity alone grants
  neither package trust nor permission to execute a program.

## Native resource lifetimes

- Check the reachable program against the selected ownership domains and
  protocol rules even when all compiled units are reused. Pin the effective
  rules and resource limit in the resolution receipt.
- Only a successful creation or explicit retain issues an independent ticket.
  Release consumes one ticket. The last ticket destroys its owner once.
  No ticket outlives its invocation. A [failed release](rfcs/0142-fallible-release.md)
  still consumes its ticket. Surface cleanup failure, discard uncertain
  pooled state and preserve the original outcome for explicit handling.
- Transfer an idle service descriptor exclusively to one worker step.
  Accept returns only after normal completion and successful reply validation.
  Drop on timeout, cancellation, discard or failed commit. Never cache a
  descriptor or infer adapter behavior from transcript replay.

## Checked applications

- Preserve [classifications](rfcs/0095-information-flow.md) through
  package boundaries, repeated steps, stream inputs and control-dependent
  outputs. Keep trusted native clearances explicit and pinned.
- Reevaluate the effective obligation rules against reachable typed bodies at
  each review and build. Preserve package declarations and require matching
  operator contracts. Keep graph identity separate from link policy identity.
- Require matching tickets and transitions at control-flow joins. Account for
  both outcomes regardless of observed replay. Unknown flows fail closed.
- Give a Result bound by `each` the same check as an indexed read. Keep
  the element and any Result accumulator as independent obligations.
- A supplemental operation rule needs an installed package and exact
  operator approval. Preserve existing pins. Recheck the approved entry,
  rules and native lifetimes when linking a detached snapshot.
- The standalone command or service child owns its deadline timer. Expiry
  cannot establish rollback, task completion or a safe retry. Disable native
  transcript capture at classified boundaries.
