# Contributing to GraphC

GraphC is in active development. Start with the [architecture](docs/architecture.md)
and [invariants](docs/invariants.md) before changing compiler or runtime behavior.

## Build and test

Install the pinned dependencies described in the [README](README.md#build-from-a-clean-checkout),
then run from the repository root:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev --output-on-failure
```

Use the sanitize preset for decoder and runtime changes. Follow the established
C++20, RAII and clang-format conventions in [AGENTS.md](AGENTS.md).

## Report an issue

A small, reproducible graph is particularly useful. Include:

- `graphc version` and the target platform;
- the minimal graph or method request that exhibits the issue;
- the command, policy and observed diagnostic, result or behavior;
- the expected result and whether the same behavior occurs with a fresh store.

Do not include credentials, private graph data, or sensitive provider output.
Use synthetic examples when possible.

## Propose a change

Keep changes focused. Add a regression test for behavior or invalidation fixes;
compare warm and fresh runs where caching matters. Record changes to semantics,
wire formats or trust assumptions in [docs/rfcs](docs/rfcs). Document limitations
rather than implying that a passed example proves every workload.

Do not commit generated binaries, build trees, local SQLite stores or private
keys. Native execution and live provider operations have separate trust
boundaries. Preserve those boundaries and use the isolated worker for untrusted
graphs.
