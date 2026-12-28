# RFC 0169 — Reproduce locked native application builds

`graphc build --reproducible` builds the normal standalone native executable
from a source application and writes `build-receipt.json` beside it.
`graphc build --verify-build FILE` independently rebuilds and compares a supplied
receipt. The MCP operation `graph.app_build` accepts `reproducible: true` or the
receipt object as `verify_build`. Both modes require the existing application
lock and specification access. Both disable reuse of cached queries, including
test and object evidence. The launcher supplies the policy, target, limits and
adapter approval and controls how the compiler, linker and worker are invoked.

## What is compared

`graphc.native-build/1` contains:

- `inputs` pins the exact application source and lockfile bytes as a digest of
  the relative source read set. It also pins the resolved lock and graph
  snapshot, entry, target, GraphC version, compiler stage stamps, worker,
  solver limits and effective policy digests. Native builds also pin the
  selected adapter resolution when applicable, excluding local library search
  paths from the receipt's identity.
- `link` records the generated driver source SHA-256, ordered GraphC object blob
  digests and sizes, staged adapter object SHA-256 values, linker arguments
  with staged relative paths, requested system library names, and fingerprints
  of native toolchain inputs. macOS records Clang, the linker and SDK metadata.
  Linux records the driver, linker, assembler, and the GCC tools and standard
  startup/link files that the driver can locate. Machine-local library search
  paths are omitted.
- `output` records the aggregate object-set digest and the exact executable
  size and SHA-256 before any external signing or packaging. The build response
  reports a digest of the complete receipt and its local path separately.

The receipt excludes the checkout and store paths, local commit numbers, build
directory, cache and timing counters, fixtures and launch secrets. A mismatch
identifies the first differing field and discards the candidate build before
committing the application selection. Verification compares a freshly produced
receipt to the supplied one. Distribute the expected receipt through a trusted
channel or authenticate it separately.

Use the same pinned host environment on each runner. Fingerprints identify
selected build tools and SDK inputs. Host headers, system libraries, implicit
linker inputs and runtime dependencies remain part of the operator's environment.
Matching receipts establish exact artifact agreement for those builds. A
platform's link-time signature, such as macOS ad hoc signing, is part of the
linked bytes. Sign or package the executable separately after verification.

## Compatibility

Clients request the receipt through two optional application build fields.
The receipt has its own format version and is produced after compilation and
native linking.
