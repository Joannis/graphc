# Checked SQLite key-value package

Build the local `example.sqlite` 2.0.0 package, install its exact lock and
link the GraphC command against a reviewed system SQLite 3 installation.
Run these commands from the GraphC root with development headers installed.

```sh
work=$(mktemp -d)
python3 examples/native_sqlite/build.py --bin build/dev "$work/sql"
"$work/sql/lookup" --grant sqlite.open --grant sqlite.put --grant sqlite.get --grant sqlite.close 42
```

The command returns `{"ok":42}`. A stored zero returns `{"ok":0}`.
Each invocation opens its own in-memory database and uses fixed SQL.
The caller supplies only the signed integer value.

## Failure and ownership

| Operation | Checked result |
| --- | --- |
| `sqlite.open` | Issues a single owned ticket. Failure stops the activation before a ticket can exist. |
| `sqlite.put` | Returns `{"ok":"stored"}` only after a successful insert and finalization. |
| `sqlite.get` | Returns `{"ok":n}` for an integer row or `{"error":"missing"}` for an empty query. |
| `sqlite.close` | Retires the ticket once. A failed destructor signals the host and release returns false. |

Both statement wrappers distinguish `prepare`, `bind`, `step` and `finalize`
errors. A retrieved cell of another SQLite storage class yields
`column_type`. The [consumer](build.py) uses `try` to skip the read after
a failed write. Its `using` scope checks cleanup on all returned branches.
A failed close replaces a successful value with `{"error":"close"}`.
An earlier statement failure remains the primary error if cleanup also fails.

## Compose from typed requirements

The same library supports a search by signature. The recovery policy
identifies the authorized operations and connection states. It leaves
the implementation choices to the planner.

```sh
PYTHONPATH=examples python3 - <<'PY' | build/dev/graphc call "$work/sql/app.sqlite" stdlib.compose --policy tested
import json
from native_sqlite import build as kv
handle, key = ["step", 0], ["literal", "i64", 7]
request = {
    "params": ["i64"], "output": kv.RESULT,
    "external": "native", "trust_external": True, "evidence": ["unit"],
    "recovery": kv.recovery_policy(),
    "steps": [
        {"args": [], "defer": {"error": "close"}},
        {"args": [handle, key, ["arg", 0]]},
        {"args": [handle, key]},
    ],
}
print(json.dumps({"request": request}))
PY
```

Inspect `semantic_obligations` for the one-owner bound and maximum call
counts. [Checked composition](../../tests/Integration/checked_composition.py)
stages the proposed changes, supplies replay evidence, and builds and runs
a standalone command with the selected policy.

The [manifest](package.json) names the inline GraphC wrapper for each
operation and declares ownership, effects, and imported APIs. Linking
checks the reviewed object and grants. Native code and SQLite remain
trusted. Replay exercises the GraphC control flow without accessing a live
connection. [Native integration](../../tests/Integration/native_bindings.py)
also runs separate children against SQLite and injects cleanup failures.
