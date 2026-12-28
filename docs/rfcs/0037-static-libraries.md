# 0037 — Deterministic static libraries

## Selection and trust

`graphc build DB --library NEW_DIR` packages the same units as
`--out NEW_DIR`. Choose at most one output mode. With no entry selection
the library includes every function in the selected snapshot or component.
`--root` and `--entry` include just the static call closure. The alias list
in the header and manifest is limited to the packaged functions.
`public_interface` still identifies the entire selected export surface.
Inspect the individual rows to see which aliases are present.

The policy, public interface pin, object reproduction checks and target
selection apply before opening the directory. Cross-target packaging
requires no target compiler or SDK. An uncached foreign test still needs
a matching worker. Follow [the handoff procedure](0028-cross-targets.md)
to check missing evidence on the destination.

## Encoding

Use `llvm::writeArchiveToStream` with a normal linker symbol table,
deterministic metadata, embedded object bytes, the Darwin writer for
macOS and iOS and the GNU writer for Linux. Order members by UUID, name each
`<lowercase-hyphenated-uuid>.o` and pass no input paths. A member must
contain a definition of its graph function. Reject duplicate IDs, missing
or corrupted objects, incompatible architecture, format or Apple platform,
and archive writer warnings. Packaging preserves separate compilation boundaries.
Each requested export writes a fresh package, with one
`archive_executions` counted separately from query work.

The new directory contains four files.

- `libgraphc.a` contains the target objects and archive index.
- `graphc.h` declares C11 and C++ calls and public macros.
- `graphc_guards.c` supplies the default non-returning failure handler.
- `manifest.jsonl` is written last. Its format 1 header has kind
  `graphc-static-library`, `archive` naming the library, `archive_bytes`
  and `archive_digest` equal to `hash("static-library", archiveBytes)`.
  The `digest` and build response `artifact` remain the object-set identity
  from [RFC 0009](0009-release.md). Each unit row replaces `file` with
  `member`. The usual per-object hashes cover the original object bytes.
  Discard an incomplete directory on failure.

The header, handler, manifest and host linker are outside both object and
archive hash coverage. Packaging verifies the bytes against the compilation
results. It cannot grant authenticity to those results. Release reproduction
covers the object bytes only. For handoff, consumers regenerate the library
from checked objects locally. The integration test additionally compares all
four files to the producer's output and links only the local copy.

## Embedding

Compile [the C example](../../examples/twice.c) and link one implementation
of `graphc_fail` with the library. C++ users can compile the supplied
handler as C or provide a non-returning C-ABI definition matching the
header. The host is responsible for input and output buffers, call
isolation, error handling and permissions. A linked library executes with
the privileges of its host. Keep untrusted graph evaluation in the worker.

The native API in `graphc/Runtime/Library.h` exposes
`staticLibrary(target, units)` for trusted materialized `compileUnits`
results. The caller must pass the same target and a closed set of units.
The API cannot infer optimization settings or establish dependency closure
from object files. Use `cHeader` and `cFailureHandler` for the C interface.
The implementation holds the units and archive in memory during export.

Add `--bind` for a typed host language layer over this interface. It adds an
archive member and writes manifest format 4, see [RFC 0151](0151-language-bindings.md).
