# RFC 0054 — Project discovery and local initialization

## Decision

An operator can register the stdio server once for trusted workspaces. At
launch, resolve a single project from the server's working directory. Retain
that choice for the session. A client cannot submit a path through a tool or
change projects, source trust or authorization on a running connection.

1. An explicit `--db DB` or legacy positional database preserves the old
   launch behavior and disables discovery. `--project DIR` limits discovery
   to one directory. The two settings are mutually exclusive. In either
   mode `--packages FILE` is an independent explicit source choice.
2. With no fixed path, walk upward through the nearest repository boundary
   (including a worktree's `.git` file). Stop at the first directory with
   a `.graphc` directory, recognized store or recognized sources. Never
   combine a child store with a parent's index. Stop before an enclosing
   home, temporary or filesystem root. Default to the initial directory
   if no marker is found.
3. Prefer `.graphc/graph.sqlite`, then a single root-level GraphC store
   ending in `.db`, `.sqlite` or `.sqlite3`. Probe the SQLite header and
   GraphC application identifier without opening other databases. Reject
   ambiguity, invalid default files, linked store files and linked SQLite
   sidecars. Retry a transient first-use header while another launcher
   initializes the same file. SQLite and the ordinary Store still perform
   all journal and schema checks.
4. Look for `.graphc/sources.json`, `.graphc/packages.json` or
   `graphc.sources.json`. Also recognize `sources.json` or `packages.json`
   with the exact `graphc.sources/1` discriminator. Reject multiple matches.
   Resolve each inferred directory relative to the document and require
   its canonical path to stay within the project. Open the catalog through
   the existing pinned local source reader. External catalogs require
   explicit `--packages`.
5. `--show-project` emits a one-shot JSON description. Ordinary discovery,
   initialization messages and tool enumeration leave the inferred store
   unopened. First graph use opens it with the normal migration semantics,
   creating an empty `.graphc/graph.sqlite` if needed. New default projects
   get ignore rules for the local store, catalog and source configuration.
   Preserve existing ignore rules.

## Bootstrap

`graphc init [DIR]` is explicit permission to install the bundled standard
library in an empty default store. It uses the same root selection, creating
an explicit directory if needed. Build the [standard catalog](0050-standard-library.md)
from embedded recipes, select all standard packages on the 2.x line, and
use the ordinary tested package transaction, pinned base and publication
checks. A supplied `.graphc/graphc.lock` must match the application manifest
and resolve exactly in the generated catalog. A local configuration cannot
introduce its own implementation into a fresh installation.

The relative catalog reference lives in `.graphc/sources.json`. Keep the
portable `graphc.lock/1` file for reinstalls. If verification or publication
fails, no application commit is published. Complete immutable objects or
pins may remain for a retry. The ordinary graph receipt remains authoritative.
Reinitialization checks the installed receipt, lock and catalog integrity.
It can reconstruct missing local files, never updates pins, and reports
whether it built a catalog or performed installation verification.
Existing custom stores, policies and migrations remain under the operator's
control through the explicit CLI.

## Trust and compatibility

Use automatic discovery in trusted local workspaces. A discoverable catalog
is a launcher-selected list of candidate packages. The existing server
defaults still prohibit specification edits and package installation.
No project file selects editing privileges, verification policy, live
capabilities, a runner or a registry. Treat a workspace with concurrent
untrusted filesystem writers as outside this trust boundary. Use an explicit
trusted store and sources for such clients. This changes launcher behavior
only. Wire formats, package identities, query keys and storage stay unchanged.

`api.project` covers fresh and simultaneous startup, nested and explicit
launches, local verification, lock-only restore, idempotence, refused
conflicts, unrelated SQLite databases, linked files and external catalogs.
