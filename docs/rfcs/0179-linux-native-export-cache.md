# RFC 0179 — Reuse standalone Linux native exports

Extend [RFC 0171](0171-local-native-export-cache.md) to native Linux
commands built with the managed system GCC, glibc and GNU BFD linker. The
ordinary graph, object and policy checks precede lookup. The generated host
source and transitive headers go through the same fixed preprocessing
command on every lookup. Unknown toolchains, incomplete local observations,
custom specs, preload configuration and unsupported link options take the
ordinary build path. Adapter, service, task, cache-disabled and native
reproduction builds use their existing paths.

The Linux recipes have distinct versioned local keys. The driver key binds
the preprocessed bytes, effective compiler and assembler, their environment
and system toolchain inputs. The program key adds the generated host
source, entry, arena limit, exact ordered GraphC objects, launch target,
policy and evidence pins. A compatible driver survives GraphC body edits.
The program record also pins GNU ld's actual dependencies, including startup
objects, linker scripts, script-expanded libraries, loader and archives, as
well as the relevant lookup directories and unsuccessful absolute lookups.
A new file that shadows a linked input invalidates reuse.

Linux uses the private, disposable record store described in RFC 0171.
Toolchain identification is itself memoized with file identities for the
resolved tools, plugins, loader dependencies and lookup locations. GCC
diagnostics identify the built-in specs and search paths under GraphC's
fixed environment. Changes and unsupported diagnostics invalidate the
corresponding observation. Local identities assume an operator-managed
toolchain and a filesystem with stable inodes and nanosecond change
timestamps. The cache supplies no application approval, query evidence or
portable build receipts.

On a hit, the exporter verifies the record and restages the bytes to a
separate inode. It checks cancellation and revalidates the relevant file
identities at publication. The existing no-replace destination rule
applies to each contender. A hit reports zero host compilations and zero
links. Driver reuse reports one link and zero host compilations. The
macOS recipe keeps its existing cache domains and format.

Run the ordinary executable integration tests for body, dependency, signature,
policy, budget, cache corruption and publication races. In a disposable
GCC/glibc Docker overlay, change header selection, compiler file identity and
linker script contents, and compare each version with a cache-disabled export.

    python3 tests/Integration/linux_native_cache_inputs.py /path/to/graphc --disposable
