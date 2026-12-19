# Four-channel telemetry report

[The sample agent](../examples/telemetry.py) creates a program on a new branch
head through the public MCP stdio interface. Its only authoring operations are
begin, batch, verify, compile, execute and commit. Python constructs GraphC data
and checks replies. The compiled application contains the parser, aggregator
and reporting logic and runs independently of the authoring client.

## Run it

From a repository with the release preset built, use a fresh directory.

```sh
work=$(mktemp -d)
python3 examples/telemetry.py --bin build/release --db "$work/telemetry.sqlite"
build/release/graphc verify "$work/telemetry.sqlite" -O2 --policy release
build/release/graphc run "$work/telemetry.sqlite" -O2 --stdin -- 10 < examples/readings.csv
build/release/graphc build "$work/telemetry.sqlite" -O2 --policy release --exe "$work/report"
"$work/report" 10 < examples/readings.csv
printf '0,5\n0,21\n1,-4\n' | "$work/report" 10
```

The sample file has seven valid readings, three malformed rows and one blank
row. Channel 0 has three readings with a sum of 125, a mean of 41 and two
readings at or above the threshold. Channel 3 has no data. The last command
illustrates a different input without editing or rebuilding the graph.

## Data contract

Each record is a single ASCII line containing a channel digit from 0 to 3,
a comma, an optional minus sign and one to six decimal digits. Leading zeros
are accepted. LF and CRLF terminate rows. A final unterminated record is
accepted. A lone CR is invalid. The input has no header, whitespace trimming,
quoting or escaped fields. Any malformed row increments `invalid` once.
Empty lines increment `blank`. A trailing newline never creates an extra row.

Pass one signed i64 threshold. Each channel either returns `{"error":"empty"}`
or returns a record inside `ok` with `count`, `min`, `max`, `sum`, `mean` and
`alerts`. Mean uses signed division toward zero. Alerts count values greater
than or equal to the threshold. The 16 MiB input limit and six-digit bound keep
even a sum of one reading per byte within signed 64-bit range.

The report [matches each Result](agents.md#handle-fallible-graphc-calls)
before adding it to the channel array. For example, the single row `2,0`
produces one measurement with a mean of zero on channel 2 and an explicit
`empty` error on each of the other three channels.

## What gets checked

| Unit | Behavior |
| --- | --- |
| `ascii_digit` | Classify a byte using signed comparisons. A contract checks the ASCII digit range. |
| `parse_byte` | Advance the row state and reject invalid separators, signs, digits or CR placement. |
| `record_reading` | Update a single channel using a record accumulator. |
| `finish_row` | Accept, reject or skip the row, update a fixed array and reset the parser. |
| `step` | Dispatch on LF and call the parser or row handler. |
| `summarize` | Handle empty channels and compute means. A contract checks result selection and evaluation safety. |
| `main` | Traverse the byte snapshot, finalize the last row and return four summaries. |

The initial commit requires 10 tests covering 520 cases, two contracts and
fresh object reproduction for all seven functions. The proofs cover the two
named helper properties only. A complete unrolling of the main loop exceeds
the solver's iteration budget. The [integration test](../tests/Integration/telemetry.py)
compares both the JIT and native application with an independent Python
parser, including 30,000 generated rows. It checks both optimization settings
and compares release evidence with cache-disabled verification.

The test then changes only the implementation of `ascii_digit`. The classifier
and its one contract require rechecking. Five empirical tests are reachable
through callers. The other six objects, five tests and one formal result
stay reusable. The test asserts the exact affected UUIDs.

## Maintain the application through MCP

[The refactoring agent](../examples/refactor.py) opens a new branch from
`main`. Run these commands in the same shell after building the example.

```sh
python3 examples/refactor.py --bin build/release --db "$work/telemetry.sqlite" --branch alerts
build/release/graphc verify "$work/telemetry.sqlite" -O2 --branch alerts --policy release
build/release/graphc build "$work/telemetry.sqlite" -O2 --branch alerts --exe "$work/alerts"
"$work/alerts" 10 < examples/readings.csv
```

The agent discovers `record_reading`, filters its expression index by `ge`
and retrieves just the comparison and its scope. It previews a new helper
named `is_alert`. The two captured values are the measurement and threshold.
It stages that proposal, adds a negative equality boundary case and proves
that the result is true exactly when the measurement is not below the
threshold. This leaves `main` unchanged.

With the matching optimized evidence from the first example, the refactor
compiles and reproduces two objects. The new helper and its caller change.
Six previous tests rerun, along with one new test and one new contract.
All 22 release obligations are resolved before the branch advances. The
integration test checks every dataset again against the independent parser
and compares warm and cache-disabled verification results.
