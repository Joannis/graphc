# RFC 0014 — Native applications and C callers

This RFC describes the scalar ABI. [Structural values](0016-structural-values.md)
extend the entry convention, C header and command reader for composite signatures.

A GraphC function has a stable UUID-based entry symbol. The native object
already contains a wrapper with eight argument slots and a result. An
application can call it without a database or JIT. The host driver supplies
a small command adapter and the failure handler for RFC 0004.

## Entry selection

Pin a committed snapshot before selecting the entry. Accept an explicit UUID
with `--root`, or require an exact unique metadata name with `--entry`.
When neither is supplied for a command that needs an entry, accept the
only function or a single function named `main`. Reject ambiguous selection.
Names never enter native symbols, linker options or source. Selecting an
entry builds its static call closure. Plain `build` without any selection
continues to cover all functions.

`graphc run` accepts arguments as JSON values after `--` and uses the same
bounded ORC worker as `graph.execute`. `--policy` first resolves the whole
snapshot's obligations. A failed gate does not run the requested entry or
publish an executable.

## Standalone command

`graphc build DB --exe NEW_FILE` links the selected objects with a C11 command
adapter embedded in the installed compiler. Only a fixed-format UUID symbol
and scalar type tags specialize that adapter. The program accepts decimal
signed 64-bit integers with an optional minus and no leading zeros, or
`true` and `false`. It prints one JSON scalar and a newline. Wrong argument
shape or type returns 1. Guard failures return 2 and emit a JSON diagnostic
on stderr with the original function UUID and guard reason. An output failure
returns 3. The application is an ordinary native process. The CLI never
executes the linked file. Use the bounded runner to evaluate untrusted edits.

Use a private working directory next to the destination and generated relative
filenames. Invoke `/usr/bin/cc` with
[`posix_spawn`](https://man7.org/linux/man-pages/man3/posix_spawn.3.html),
a fixed environment and a 120-second deadline. Publish a successful link with
a [hard link](https://man7.org/linux/man-pages/man2/link.2.html) that fails
if the destination already exists. The destination filesystem must support
hard links. The operator must trust the compiler, system SDK, linker, output
directory, local store and any trusted artifact producer.

Native Apple object generation and the adapter target macOS 14. LLVM's default
Darwin triple produced objects marked for 28.0 when linked on a 27.0 SDK
during validation. Use the explicit macOS triple to make deployment identity
stable. This choice concerns generated programs. GraphC itself still needs
the installed LLVM, MLIR and host libraries.

Report the `executable` digest of the linked bytes separately from the object-set
digest. The host SDK and linker are external inputs. Perform one host link per
explicit executable export and report it as `link_executions`. Release evidence
establishes object reproduction only. It does not certify the host linker,
generated command adapter, native binary or packaging.

## C and C++ consumers

An object export also writes `graphc.h` with C11 and C++ compatible typed
inline calls and `graphc_guards.c` with a default failure handler. The v1
manifest includes the additive `header`, `guards` and per-unit `c_function`
fields. Callers use `int64_t` and `bool`. C++ programs should compile the
guard implementation as C or supply their own non-returning C-ABI handler.
Link all selected objects and exactly one guard implementation. Changing a
display name never changes the headers or symbols. The two support files are
derived at export time and are outside the object-set digest.
