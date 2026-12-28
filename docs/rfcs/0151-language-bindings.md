# RFC 0151 — Opt-in language bindings for library builds

A static library has a C header with hashed type names, inline wrappers and
macros. A Swift caller needs readable names and ordinary values. Generate
that layer on request, from a description that later languages can share.

## Selection

`graphc build DB --library NEW_DIR --bind swift` adds `NEW_DIR/swift`.
`--bind` takes a comma-separated list without repetition. An unknown language,
a missing `--library`, an unsupported target and an unsupported export all fail
before the directory is created. Without the flag the output is unchanged.

Only [public exports](0024-public-exports.md) present in the archive are bound.
A graph without any is rejected. `--root` and `--entry` narrow the set as usual.

## Description

A build with bindings writes manifest format 4. The unit records are those of
[RFC 0037](0037-static-libraries.md). They already state each export's name,
concrete interface, effects, C function and C types. The header adds `binding`.

| Field | Meaning |
| --- | --- |
| `format` | `graphc.binding/1` |
| `pin` | A symbol defined by the archive, see below |
| `targets` | Every triple this compiler can supply an archive for |
| `types` | One entry per non-scalar C type of the exports, keyed by C type name |

A type entry has its canonical `layout` and `names`, the sorted display names of
the [shared types](0036-shared-layouts.md) the exported functions refer to. Look
up a nested layout by equality with another entry. The C members follow from the
layout: `f_FIELD` in a record, `tag` and `as_CASE.f_FIELD` in a variant, `span`
and `nodes` if it is recursive, `length` and `items` in bounded sequences, and
`ok`, `value` and `error` in a result. Enum constants number the labels from 0.
Variant cases number the labels in lexicographic order.

A generator is a function from the manifest records and the package files to a
set of new files. [The library](../../lib/Bindings) links the value and JSON
code only, so it cannot consult the graph or the compiler. There is no loader for
external plugins. Other tools can read the same manifest.

## Interface pin

Entry symbols contain function UUIDs. An edited signature keeps its symbols, so
a stale wrapper would link and pass a wrong frame. With `--bind` the archive has
one more member, `graphc_interface.o`. It defines
`graphc_interface_<object ABI>_<public interface digest>`. Generated code
references that symbol. An archive for another interface, another object ABI or
from a build without `--bind` fails to link.

The pin does not cover function bodies. Archives with the same interface and
different behavior are interchangeable at link time. Compare the manifest's
`digest` and `archive_digest` to identify one build. A pin is a consistency
check. It is not a signature.

## Swift package

`swift/GraphCProgram` is a SwiftPM package with these parts.

- `GraphCArchive.xcframework` holds the archive in the slice for its target.
- `CGraphCProgram` is a C module with the generated header, failure handler, pin
  and, if needed, the memory runtime.
- `GraphCProgram` is the Swift layer. All its public names are inside
  `enum GraphC`, so a type called `Color` does not collide with SwiftUI.

| Graph type | Swift type |
| --- | --- |
| Integers, floats, `bool` | The type of the same width |
| Record | `struct` |
| Enum, variant | `enum`, with associated values and `indirect` as needed |
| Result | `Swift.Result` |
| Fixed array, bounded vector | `Array`, with the limit in the documentation |
| Bounded or owned string | `String` |
| Owned `bytes`, owned vector of inline values | `[UInt8]`, `Array` |
| `view` or `mut` of those | The same type, `inout` for `mut` |

The type system has no optional. A `none`/`some` variant becomes an ordinary
enum. An error that is not a record, enum or variant is wrapped in
`GraphC.Failure`, because `Swift.Result` requires an `Error`.

Functions and members keep their exact labels. Type names are the display names
in upper camel case. An unnamed shape is named by its first use in export order,
such as `ParseResult`. Give a layout a `type` node with a name to keep its Swift
name stable. Equal shapes are one Swift type, and further names are aliases.
A label that Swift reserves, such as `init` or `self`, gets a numeric suffix.
Names are metadata. A rename changes the Swift source but not the interface digest.

### Ownership

Functions with the memory effect take `memoryBytes`. Each call allocates an
arena, copies arguments in, copies the result and `mut` arguments out and frees
the arena. No descriptor or pointer escapes. Functions with byte effects take
`input` and `outputCapacity` and return `(result:, output:)`.

Maps and sets are rejected. Their iteration order is the insertion order, which
a Swift `Dictionary` or `Set` would randomize. Records with owned fields and
collections of owned values are rejected as well. The error names the export.
External calls and task groups are already rejected for every library.

### Failure

A guard failure ends the process through `graphc_fail`. This includes a value
over its capacity and a non-finite float. The Swift layer stops with
`fatalError` if a fixed array has the wrong count or an argument does not fit
the arena. Return expected errors as a Result.

### Archives for several platforms

SwiftPM selects an archive by platform only through an XCFramework. Linker
search paths would need `unsafeFlags`, which SwiftPM refuses in dependencies, and
one path cannot serve a device and a simulator of the same architecture. The cost
is that the package works on Apple platforms only, so other targets are rejected.
An XCFramework also cannot be extended in place. Build each target with `--bind swift`,
then combine the archives and replace the generated framework.

```sh
xcodebuild -create-xcframework -library mac/libgraphc.a -library ios/libgraphc.a \
  -library sim/libgraphc.a -output GraphCArchive.xcframework
```

`Package.swift` declares the minimum version of every Apple target the compiler
supports, so it need not change. The C and Swift sources are the same for each
target. The pin is checked for the slice being linked.

The module names are fixed. Two generated packages cannot be linked into one
application, which would also define `graphc_fail` twice.

## Trust

Generated code, the C header and the host compiler are outside tests, contracts,
translation validation and object hashes. A proof about a function says nothing about
the conversion of its arguments. Review and test the binding like other host code.

## Further languages

Add a function to the table in [Bindings.cpp](../../lib/Bindings/Bindings.cpp).

- Rust cannot call the header's `static inline` functions or macros. Emit a C shim
  with one external function per export and compile it with the header. Calling
  the frame `entry` symbols directly would duplicate the checks in the wrappers.
- JavaScript uses the [WebAssembly adapter](0088-browser.md), not a static
  library. A generator could emit types and named functions over that adapter once
  `--wasm` writes the same description. `--bind` accepts only `--library` for now.
- Objective-C can include the C header directly.

## Validation

[The integration test](../../tests/Integration/bindings.py) compares builds with
and without the flag, checks every rejection, compiles a client with SwiftPM in
debug and release, checks values and guards, and requires a link failure for
two mismatched archives. The Swift steps need Xcode and are reported as skipped
elsewhere. [Unit tests](../../tests/Unit/BindingsTest.cpp) run the generator on a
handwritten manifest for each Apple platform. No graph, query, store or object
version changes.
