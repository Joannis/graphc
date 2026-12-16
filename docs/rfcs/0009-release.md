# RFC 0009 — Release evidence and object sets

Accepted for pure graph functions and the native v1 ABI.

## Release policy

Each policy extends the default independently. All require type and effect checks
and success of every attached test, contract and proof. The `tested` policy requires
a unit test per function and `critical` requires a verified contract per function.
The `release` policy requires at least one passing integration test and byte-for-byte
reproduction of every function's native object. It does not impose a new contract
requirement. Operator-selected policy governs publication even when a client probes
a different policy on its draft. [Custom policies](0027-evidence-policies.md)
can combine these checks and pin exact obligation revisions. Requests
cannot override a custom launch policy.

A test may declare `"suite":"integration"`. The default `unit` is omitted from the
canonical payload. An integration subject must have a call edge to another function.
The worker executes its linked implementation closure. This is a declared integration
example. The call edge does not establish dynamic branch coverage. Changing the suite
is a protected specification edit. Both suites produce empirical evidence.

After ordinary obligations pass, the `reproduce` query compares the compiled object
with a new materialization, LLVM lowering and machine-code generation from the checked
function, using fresh compiler contexts. Its identity includes all three stage versions
and the [selected target](0028-cross-targets.md). It observes both the typed function and compiled bytes. A
mismatch fails the release and produces no reusable success. Matching inputs allow
persistent and signed cross-worker reuse of the observation. The report counts
reproduction compilations as compilation work, and identifies them separately.
A successful comparison establishes agreement of two builds in the stated environment.
It cannot establish semantic correctness or reproducibility on every future machine.

## Object sets

`graphc build DB` and `graphc verify DB` use the current main snapshot by default.
They accept either `--branch NAME` or `--snapshot N`, and report the resolved local
`commit` number. Build also accepts an optional root function. A root includes all
statically reachable implementation dependencies, even across a cycle. The CLI
reports object count and an `object-set`
digest over GCV1 `[1,target_identity]` followed by sorted, fixed-width pairs of
16-byte function UUID and 32-byte object blob digest. Nonsemantic metadata and tests
are outside this identity. The separate snapshot digest identifies the program used.

With `--policy`, resolve that policy on the whole snapshot before writing. A release
export checks the output hashes against the reproduction evidence, including with
`--no-cache`. Without a requested policy, build only the selected typed units.
The compilation API is shared with `graph.compile`. Filesystem writes are exclusive
to the trusted CLI.

With `--out DIR`, create a new directory and write one `UUID.o` per selected function.
Write `manifest.jsonl` last. Its first record gives the format, target, unit count and
digest. Each subsequent record supplies the UUID, filename, interface, entry and
implementation symbols, byte count and content digest. Validate the full manifest and
objects before use. An interrupted write can leave a partial directory. Objects need
the [v1 failure handler and ABI](0004-executable-semantics.md).
[RFC 0014](0014-native-applications.md) adds C support files and a separate,
explicit executable link mode. Ordinary artifact export never executes the program.
The [release test](../../tests/Integration/release.py) also uses the host C compiler
to link a [minimal adapter](../../tests/Integration/link.c) and both objects from the
release example. The adapter references the caller through its manifest entry point
and supplies the failure handler. This checks symbol resolution on the host. ORC
execution and runtime guards are tested separately in the isolated worker.
