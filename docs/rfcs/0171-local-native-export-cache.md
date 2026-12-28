# RFC 0171 — Local standalone executable reuse

After the ordinary graph, policy and object checks, a native command build can
reuse a locally linked program. The cache is private to the launcher user and
lives under the launcher's XDG_CACHE_HOME or ~/.cache. Records are partitioned by
the canonical database path and carry no evidence, release authority or
application approval. The cache is disposable.

The eligible toolchain is the default macOS command compiler with a selected
Xcode installation, the expected SDK layout and the SDK's own libraries. The
launcher-directory configuration supplies no additional search paths. Existing
builds on other toolchains, with local library overrides, with adapter bindings
or with a native service or task host continue to link fresh. The same applies
to cache-disabled and native reproduction builds.

The `graphc.native-cache/1` recipe binds the command entry, target and compiler
profile, arena budget, exact generated host source, ordered GraphC objects and
current checked policy and evidence. Source applications also pin the written
lock and the source read set. Native commands with external grants take the
fresh path. The host compilation recipe keys a reusable driver object separately
by its exact preprocessed input and fixed host compiler configuration, so a
GraphC body edit can reuse an unchanged driver. Preprocessing observes the
active header search on every access. Host tool and linker inputs are pinned
by local file identity, including inode, size and nanosecond change time. This
recipe assumes a locally managed toolchain, an operator-controlled cache and a
filesystem providing stable file identities. The Apple linker trace pins actual
loaded stubs and archives. A change to the host selector, tools or library
inputs makes the entry stale. Check the observed SDK paths against the selected
installation and revalidate the linked inputs before publishing a cache hit. The
native cache format is local and is excluded from query
attestations, transfer and portable build receipts.

Validate record keys, identity, size and checksums before materializing any
artifact. Publish complete entries atomically after a successful export. Write
and publish an independent executable through the destination's private staging
area, using the existing no-replace rule. A stale or corrupted cache entry must
fall back to fresh work. The response counts actual host compilations and native
links and measures lookup, compiler, linker and output materialization time
separately. Cached query and link results do not count as executed work.
