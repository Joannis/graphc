# RFC 0147 — Check native provider imports against wrapper declarations

Implemented for checked native and transport contracts. Extends
[RFC 0060](0060-native-package-bindings.md) and
[RFC 0143](0143-inline-native-wrappers.md).

## Decision

An annotated provider must account for the external symbols left in its
relocatable object. GraphC takes the union of `wrapper.calls` for every
operation in the selected native contract, or the `calls` lists of all
callbacks in a `graphc.transport-wrappers/1` contract. The object can
contain helpers and operations that the entry never invokes. Restricting
the check to the current grants would reject those valid objects.

The CLI checks `graphc package adapter` on the temporary object after
checking its provider export and before creating the destination file.
Every native build checks each adapter and transport again after validating
the target and SHA-256 pin. This check inspects the exact bytes staged for
linking. It covers operator-built objects too. It runs on cached builds
and fresh builds, outside the incremental query cache.

The package layer supplies the import check to the runtime's C compiler
driver. The driver needs no knowledge of the package schema. LLVM reads
the relocatable object without loading the adapter. A missing declaration
raises a recoverable `native_import` diagnostic with the library and
symbol. A malformed object fails inspection. Neither path publishes a
new artifact. Existing path, digest, ABI, resource and grant checks remain
in force.

## Imported symbols

Use LLVM 22's object reader for native Mach-O and ELF. Check all undefined
symbols including weak references. Common relocatable objects can leave
an external symbol's kind unspecified. For a conservative check, imported
data also requires an explicit declaration. Ignore local definitions.
A call can disappear through optimization, and a macro can emit no code.
Allow declarations without a corresponding import.

Remove a single Mach-O C linkage underscore. Recognize only exact known
aliases. The implementation lists each mapping in
[NativeImports.cpp](../../lib/Packages/NativeImports.cpp).

* The Darwin and glibc errno accessors correspond to `errno`.
* Darwin inode variants correspond to `stat`, `lstat` and `fstat`.
  The glibc C23 name for `strtoul` maps to the source spelling.
* Selected fortified memory, file, socket and path calls map to their
  source APIs. On ELF, glibc's fortified `__poll_chk` requires a
  declaration of `poll` or the exact symbol. The alias never authorizes
  a new operation. Compiler substitutions `bzero` and `bcmp` require
  `memset` and `memcmp` respectively, unless declared directly.
* A short list of compiler-generated stack guards, the Darwin stack
  probe and the ELF global offset table are implicit toolchain imports.
* Only a sanitizer build recognizes the driver's ASan and UBSan runtime
  imports. These cover instrumented accesses, checked arithmetic, stack
  and global registration, runtime startup and teardown. On ELF this
  includes GCC's `__asan_poison_stack_memory` for stack lifetimes.
  The compiler also emits ASan memory operations for ordinary C aggregate
  initialization and copying. The object cannot distinguish these from
  instrumented calls to the corresponding memory functions. Check explicit
  source calls in the adapter review. Ordinary memory function imports
  always require a declaration.

There is no general exemption for builtins or names starting with an
underscore. A differently configured compiler can introduce additional
imports, including memory calls for a large aggregate initializer. Such
objects require review and matching declarations.

## Trust and compatibility

This check catches discrepancies between declared coverage and imported
symbols. An import table cannot establish which wrapper reaches a symbol,
how return codes are checked, how a library implements its own calls, or
which effects run through a function pointer. Local definitions and
inlined code can hide source-level calls. Adapter review, source checks,
typed graph verification, explicit grants and live conformance observations
remain separate. System libraries and the selected compiler remain trusted.

Historical unannotated contracts retain their existing trust model and
make no checked-coverage claim. A checked contract with an empty list of
calls permits only implicit toolchain imports. The package digest already
pins the complete contract. The native receipt pins the reviewed object.
This link-time acceptance check introduces no new serialized field or
global catalog invalidation.

## Validation

[The integration test](../../tests/Integration/native_imports.py) removes
a SQLite import declaration while keeping the source pin, verifies that
the compiler produces no object, and restores the declaration. It rejects
unknown imports with sanitizer-style names on both presets. Synthetic
relocatable objects exercise the declared and undeclared fortified poll
import, GCC stack instrumentation and unrecognized suffixes. The tests
check the object format and sanitizer mode independently. The link tests
supply updated objects with an extra SQLite function or POSIX call.
Both cached and fresh links must reject the undeclared import without
creating an executable. Restoring the original provider preserves the
existing resolution and reusable graph evidence. The transport fixture
exercises the platform errno mapping.
