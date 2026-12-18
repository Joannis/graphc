# Rally score margin

Rally is the two-player table tennis scoreboard in the GraphPkg
workspace. This standalone command takes two completed score queries
and computes the first player's lead. A negative margin means the
second player is ahead. It needs no package dependencies, database
access or service grants. To try it from the GraphC checkout, use a
private copy for the generated lock and store.

```sh
example=$(mktemp -d)
cp examples/rally_margin/*.json "$example"
build/dev/graphc build --project "$example" --policy critical
build/dev/graphc run --project "$example" --locked --policy critical -- '{"ok":8}' '{"ok":5}'
build/dev/graphc run --project "$example" --locked --standalone -- --task-stats '{"ok":8}' '{"ok":5}'
```

Both runs return `{"ok":3}`. The [entry](graph.json) spawns two calls
to the same pure validator. Each sends a complete Result on a separate
channel. The join inspects both before subtracting the away score from
the home score. Early cancellation could leave a caller-supplied Result
unchecked. All branches here handle both outcomes.

| Home | Away | Result |
| --- | --- | --- |
| `{"ok":0}` | `{"ok":999}` | `{"ok":-999}` |
| `{"error":101}` | `{"ok":5}` | `{"error":101}` |
| `{"ok":8}` | `{"ok":1000}` | `{"error":-3}` |
| `{"error":101}` | `{"ok":-1}` | `{"error":-4}` |

The [contracts](contracts.json) establish four claims. The validator
preserves query errors and rejects scores outside 0–999. Its
[projection](../../docs/rfcs/0079-guarantee-projections.md) states
exactly when validation succeeds and preserves the successful value.
The join specifies subtraction and error handling on validated inputs.
The entry uses the projection and join contract to prove that success
occurs exactly for two valid scores and the result equals their signed
difference in −999 to 999. Changing a validator error code can preserve
that entry proof while requiring new tests and new executable code.

The [integration test](../../tests/Integration/tasks.py) checks this
edit against a fresh build. The [live example](../rally_query.py)
supplies replayed SQLite results. A separate private database with no
concurrent writer keeps its example reads consistent. Rally's HTTP
service uses a transaction to read both scores in one snapshot.
