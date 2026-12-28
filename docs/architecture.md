# Architecture

GraphC has one persistent program representation. A snapshot resolves UUIDs to immutable
semantic revisions. Compiler IR and cached artifacts can be discarded and derived again.
The following boundaries describe the design. The README tracks implemented features.

1. **Graph** owns canonical data, identities, typed edges, SQLite transactions and roots.
2. **Query** validates recorded reads of graph facets and child query results. It compares
   outputs after recomputation so an unchanged result stops propagation.
3. **Semantics** resolves shared layouts and typed constants and checks signatures, operations and effects
   before lowering or proof.
4. **Verification** resolves test and contract obligations. Each record says what ran,
   which assumptions it used and which status it established. Paired checks
   compare two immutable views over shared inputs and may use proved callee
   guarantees. They never dispatch native execution.
5. **Dialect and lowering** materialize a snapshot as MLIR, verify it, lower to the LLVM
   dialect and translate to LLVM IR. Node UUIDs provide stable locations.
6. **Runtime** emits target-specific objects. A separate bounded worker links and executes
   an explicit set of objects. The CLI can also export linkable archives or native
   executables. Agents cannot supply arbitrary native objects as graph data.
   The checker tracks moves and loans. Lowering inserts releases on normal
   scope exit. The worker reserves a byte region before installing its
   filter and imports each case into a fresh arena. Graph code sees typed
   collections. Only the runtime resolves their tickets to storage.
   A supervisor validates external calls against the linked graph and
   explicit launcher grants or a test recording. Only the supervisor can
   start a configured provider. A provider receives one typed JSON request.
   For standalone execution an operator can link an explicitly pinned
   native adapter. The executable checks grants and call sites and owns
   native resources for one command or service step. Verification uses
   recordings without loading adapters.
   For a pure task entry, the worker and linked command share a bounded
   scheduler. Each call runs in its own child. Only the coordinator can
   publish completed values to subsequent tasks or return the join result.
   A standalone TCP service has its own supervisor. It holds the granted
   sockets, bounds each graph step in a separate process and validates
   the result before committing state or dispatching a network action.
   The scheduler multiplexes peer tasks over nonblocking sockets. It
   serializes shared state or runs isolated state updates in parallel.
   The supervisor can hold a pinned transport across all steps for a
   peer. Operators supply path grants only to the standalone executable.
   The application and HTTP protocol are graph functions.
7. **API** provides structured operations shared by a native library, CLI and stdio MCP.
   A transaction can be inspected and checked before it moves a branch head.
8. **Artifact exchange** requires explicit worker trust and compatible inputs. The local
   store is sufficient to build and verify programs without a network service.

## Decisions

- [0001 — Out-of-tree toolchain](rfcs/0001-toolchain.md)
- [0002 — Graph identity and snapshots](rfcs/0002-identities.md)
- [0003 — Persistent red-green evaluation](rfcs/0003-query-engine.md)
- [0004 — Executable semantics and runtime ABI](rfcs/0004-executable-semantics.md)
- [0005 — Attached tests, policies and evidence](rfcs/0005-evidence.md)
- [0006 — Contract verification](rfcs/0006-contracts.md)
- [0007 — Agent transactions and diffs](rfcs/0007-transactions-and-diffs.md)
- [0008 — Signed cache exchange](rfcs/0008-cache-exchange.md)
- [0009 — Release evidence and object sets](rfcs/0009-release.md)
- [0010 — Deterministic property tests and bounded fuzzing](rfcs/0010-sampled-tests.md)
- [0011 — Portable graph snapshots](rfcs/0011-portable-snapshot.md)
- [0012 — Structurally shared snapshot bindings](rfcs/0012-binding-pages.md)
- [0013 — Whole-program validation summaries](rfcs/0013-function-index.md)
- [0014 — Native applications and C callers](rfcs/0014-native-applications.md)
- [0015 — Local values, bounded iteration and bit operations](rfcs/0015-local-values-and-folds.md)
- [0016 — Structural values](rfcs/0016-structural-values.md)
- [0017 — A read-only input effect](rfcs/0017-input-snapshots.md)
- [0018 — Addressing expressions within a revision](rfcs/0018-expression-paths.md)
- [0019 — Extracting a function](rfcs/0019-function-extraction.md)
- [0020 — Restricting the worker after linking](rfcs/0020-worker-filter.md)
- [0021 — Portable contract checks](rfcs/0021-smt-replay.md)
- [0022 — Expression locations in failure reports](rfcs/0022-guard-sites.md)
- [0023 — Bounded byte output](rfcs/0023-output.md)
- [0024 — Protected public exports](rfcs/0024-public-exports.md)
- [0025 — Moving a closed library between graph stores](rfcs/0025-components.md)
- [0026 — Inductive verification of a bounded fold](rfcs/0026-loop-invariants.md)
- [0027 — Declarative publication policies](rfcs/0027-evidence-policies.md)
- [0028 — Cross-compilation and target evidence](rfcs/0028-cross-targets.md)
- [0029 — Bounded input uploads and worker pipelines](rfcs/0029-session-input.md)
- [0030 — Persistent binary test fixtures](rfcs/0030-fixtures.md)
- [0031 — Preview and pin an edit batch](rfcs/0031-batch-review.md)
- [0032 — Typed graph constants](rfcs/0032-typed-constants.md)
- [0033 — Checking every position in a sequence](rfcs/0033-proof-index.md)
- [0034 — Local names in a batch](rfcs/0034-batch-references.md)
- [0035 — Stage a review in the same session](rfcs/0035-staging-a-review.md)
- [0036 — Shared type definitions](rfcs/0036-shared-layouts.md)
- [0037 — Deterministic static libraries](rfcs/0037-static-libraries.md)
- [0038 — Session-specific tool catalogs](rfcs/0038-selected-tools.md)
- [0039 — Composite layout dependencies](rfcs/0039-composite-layouts.md)
- [0040 — Constants with shared types](rfcs/0040-constant-layouts.md)
- [0041 — Protect helpers that control assertions](rfcs/0041-assertion-helpers.md)
- [0042 — Stable expression identities and three-way merge](rfcs/0042-expression-identities.md)
- [0043 — Dynamic collections, Unicode strings and numeric types](rfcs/0043-dynamic-values.md)
- [0044 — Typed external calls and recorded I/O](rfcs/0044-external-calls.md)
- [0045 — Structural search and coordinated refactoring](rfcs/0045-structural-refactoring.md)
- [0046 — Function equivalence and composition of proved guarantees](rfcs/0046-equivalence.md)
- [0047 — Owned collections, borrowing and memory budgets](rfcs/0047-owned-collections.md)
- [0048 — Nested storage and streamed execution](rfcs/0048-nested-storage.md)
- [0049 — Versioned graph packages](rfcs/0049-versioned-packages.md)
- [0050 — Standard packages and equivalence through storage](rfcs/0050-standard-library.md)
- [0051 — Semantic library discovery and pinned composition](rfcs/0051-semantic-library.md)
- [0052 — Verified dataflow composition](rfcs/0052-verified-dataflow.md)
- [0053 — Semantic generics and proof transfer](rfcs/0053-semantic-generics.md)
- [0054 — Project discovery and local initialization](rfcs/0054-project-discovery.md)
- [0055 — Invocation bounds and shared arena proofs](rfcs/0055-composable-bounds.md)
- [0056 — Static UTF-8 output](rfcs/0056-static-text.md)
- [0057 — TCP grants and persistent GraphC services](rfcs/0057-tcp-services.md)
- [0058 — Bounded HTTP/1.1 messages in GraphC](rfcs/0058-http.md)
- [0059 — Bounded asynchronous service tasks](rfcs/0059-service-scheduling.md)
- [0060 — Native bindings for versioned graph packages](rfcs/0060-native-package-bindings.md)
- [0061 — Package transports and launcher-supplied paths](rfcs/0061-service-transports.md)
- [0062 — Structured flow and cleanup](rfcs/0062-structured-flow.md)
- [0063 — Bounded native transfers](rfcs/0063-bounded-native-transfers.md)
- [0064 — Package workspaces](rfcs/0064-package-workspaces.md)
- [0065 — Application projects](rfcs/0065-application-projects.md)
- [0066 — Typed launcher options](rfcs/0066-typed-native-options.md)
- [0067 — Forwarded native contracts](rfcs/0067-forwarded-native-contracts.md)
- [0068 — Resource lifetimes and service leases](rfcs/0068-resource-lifetimes.md)
- [0069 — Readable byte fixtures](rfcs/0069-readable-byte-fixtures.md)
- [0070 — Resource lifetimes in semantic composition](rfcs/0070-native-composition-lifetimes.md)
- [0071 — Service action lifetimes](rfcs/0071-service-action-lifetimes.md)
- [0072 — Checked application obligations](rfcs/0072-application-obligations.md)
- [0073 — Checked projects and Results](rfcs/0073-checked-projects-and-results.md)
- [0074 — Operator approval of checked links](rfcs/0074-checked-package-links.md)
- [0075 — Scheduled results](rfcs/0075-scheduled-results.md)
- [0076 — Obligation diagnostics](rfcs/0076-obligation-diagnostics.md)
- [0077 — Integer reduction proofs](rfcs/0077-integer-reduction-proof-cost.md)
- [0078 — Checked composition and recovery](rfcs/0078-checked-composition.md)
- [0079 — Guarantee projections](rfcs/0079-guarantee-projections.md)
- [0080 — Incremental application obligation checks](rfcs/0080-obligation-summaries.md)
- [0081 — Structured task groups](rfcs/0081-structured-task-groups.md)
- [0082 — Algebraic variants and bounded recursive values](rfcs/0082-variants.md)
- [0084 — Higher-order functions with finite environments](rfcs/0084-callbacks.md)
- [0085 — Checked semantic specialization](rfcs/0085-semantic-templates.md)
- [0086 — Forward-mode automatic differentiation](rfcs/0086-forward-differentiation.md)
- [0087 — MLIR GPU kernels and isolated device execution](rfcs/0087-gpu-kernels.md)
- [0088 — Standalone browser WebAssembly](rfcs/0088-browser.md)
- [0089 — Profile-guided implementation selection and specialization](rfcs/0089-profile-guided-optimization.md)
- [0090 — Verified state-preserving hot reload](rfcs/0090-live.md)
- [0091 — Relational specification adequacy](rfcs/0091-adequacy.md)
- [0092 — Discovery of checked inductive and intermediate facts](rfcs/0092-invariants.md)
- [0093 — Validation from the semantic graph through LLVM IR](rfcs/0093-translation.md)
- [0094 — Temporal properties over executable event transitions](rfcs/0094-temporal.md)
- [0095 — Information flow across classified exports](rfcs/0095-information-flow.md)
- [0096 — Crash consistency of executable persistence plans](rfcs/0096-crash-consistency.md)
- [0097 — Retry, ordering and replica consistency](rfcs/0097-distributed.md)
- [0098 — Portable proof certificates for executable contracts](rfcs/0098-certificates.md)
- [0099 — Reverse-mode differentiation and vector–Jacobian products](rfcs/0099-reverse-ad.md)
- [0100 — Refreshing derivative entries across compatible edits](rfcs/0100-stable-derivatives.md)
- [0101 — Fixed products on Metal and WebGPU](rfcs/0101-gpu-products.md)
- [0102 — Publication policies for reviewed semantic analyses](rfcs/0102-analysis-policy.md)
- [0103 — Eligibility of executable inputs to semantic analyses](rfcs/0103-analysis-resolutions.md)
- [0104 — Checked WebGPU batches with a WebAssembly reference](rfcs/0104-browser-gpu.md)
- [0105 — Structured forms in expression operands](rfcs/0105-nested-forms.md)
- [0106 — Portable proofs for bounded recursive values](rfcs/0106-tree-certificates.md)
- [0107 — Algebraic laws over helper calls and compound values](rfcs/0107-compound-laws.md)
- [0108 — Application behavior over typed call traces](rfcs/0108-application-behavior.md)
- [0109 — Checked structural recursion on bounded variants](rfcs/0109-structural-induction.md)
- [0110 — Owned sequence contracts across calls and control flow](rfcs/0110-storage-proofs.md)
- [0111 — Concurrent commits and retries over typed GraphC handlers](rfcs/0111-transactions.md)
- [0112 — Operator-controlled native conformance and trust accounting](rfcs/0112-adapter-conformance.md)
- [0113 — Export proof coverage and witnessed operations](rfcs/0113-proof-coverage.md)
- [0114 — Hierarchical composition with checked subplan pins](rfcs/0114-hierarchical-composition.md)
- [0115 — Counterexample-guided implementation repair](rfcs/0115-counterexample-guided-repair.md)
- [0116 — Specification and abstraction synthesis](rfcs/0116-specification-synthesis.md)
- [0117 — Proof-guided implementation planning](rfcs/0117-proof-guided-planning.md)
- [0118 — Continuous verified optimization](rfcs/0118-continuous-optimization.md)
- [0119 — Asynchronous task trees](rfcs/0119-async-runtime.md)
- [0120 — Verified additions to a package export](rfcs/0120-export-refinement.md)
- [0121 — Durable live state and response recovery](rfcs/0121-durable-live-state.md)
- [0122 — Hot reload on a retained event listener](rfcs/0122-live-listener.md)
- [0123 — Bounded scalar grids in isolated workers](rfcs/0123-scalar-grids.md)
- [0124 — Typed tensor programs and reviewed device placement](rfcs/0124-tensor-programs.md)
- [0125 — Portable tensor bundles for WebAssembly and WebGPU](rfcs/0125-browser-tensors.md)
- [0126 — Check initial guard failures before nested algebraic laws](rfcs/0126-first-application.md)
- [0127 — Validate CPU object instructions against typed semantics](rfcs/0127-object-validation.md)
- [0128 — Validate the linked WebAssembly entry and memory frame](rfcs/0128-linked-wasm.md)
- [0129 — Validate GPU dialect programs and published device source](rfcs/0129-device-validation.md)
- [0130 — Exchange parameterized verification results](rfcs/0130-analysis-exchange.md)
- [0131 — Review, sign and independently check a portable release](rfcs/0131-release-bundles.md)
- [0132 — Quorum-gated release deployment and offline activation](rfcs/0132-deployment.md)
- [0133 — Serve pinned decisions across a rolling activation](rfcs/0133-replica-listener.md)
- [0134 — Validate worker byte input, static text and captured output](rfcs/0134-byte-validation.md)
- [0135 — Check ordered external calls through the worker ABI](rfcs/0135-call-validation.md)
- [0136 — Validate storage and buffered calls across CPU lowering](rfcs/0136-storage-validation.md)
- [0137 — Check scheduled channels and compiled task entries](rfcs/0137-task-validation.md)
- [0138 — Require independent translation evidence for every reachable CPU entry](rfcs/0138-program-validation.md)
- [0139 — Validate runtime-sized traversals by induction](rfcs/0139-loop-translation.md)
- [0140 — Check native loop state through register allocation](rfcs/0140-machine-induction.md)
- [0141 — Separate loop preservation and output obligations](rfcs/0141-loop-obligations.md)
- [0142 — Carry native cleanup failures through using and lease](rfcs/0142-fallible-release.md)
- [0143 — Bind native entry points to checked inline GraphC wrappers](rfcs/0143-inline-native-wrappers.md)
- [0144 — Checked standard library releases](rfcs/0144-checked-standard-library.md)
- [0145 — Require failure handling on every call path](rfcs/0145-required-failure-handling.md)
- [0146 — Preserve host failures at the execution boundary](rfcs/0146-runtime-errors.md)
- [0147 — Check native provider imports against wrapper declarations](rfcs/0147-native-import-coverage.md)
- [0148 — Account for expanded application analysis work](rfcs/0148-obligation-visit-budgets.md)
- [0149 — Require complete host I/O and process supervision](rfcs/0149-supervisor-errors.md)
- [0151 — Opt-in language bindings for library builds](rfcs/0151-language-bindings.md)
- [0152 — MCP request cancellation](rfcs/0152-mcp-request-cancellation.md)
- [0154 — Finite floating-point proofs](rfcs/0154-finite-float-proofs.md)
