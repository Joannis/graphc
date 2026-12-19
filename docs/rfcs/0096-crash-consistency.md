# RFC 0096 — Crash consistency of executable persistence plans

## Decision

Use ordinary pure GraphC functions to separate application logic from a finite
persistence model. `graph.verify_crash_consistency` checks a writer
`(Request, Disk) -> Plan` against an atomic update
`specification(Request, Logical) -> Logical`. The user supplies an observation
`observe(Disk) -> Logical` and optionally a recovery program
`recover(Disk) -> Plan`. Without it restart leaves the disk unchanged. Each
program is checked through its own typed, acyclic, discrete closure. The query
reads all four dependencies from the same graph snapshot.

`Disk` is a fixed array of integer cells. `Plan` is a fixed array or bounded
vector of the following variant with the actual cell type substituted for
`write.value`. The plan lengths can differ between writer and recovery.

```json
{"variant":{
  "write":{"index":"i64","value":"i64"},
  "flush":{"index":"i64"},
  "sync":{},
  "ack":{},
  "nop":{}
}}
```

A write changes the visible cell immediately. A completed flush persists all
writes so far to one cell. Sync persists all visible cells. Before a barrier
returns the prior cut is still possible. Each naturally aligned chunk of
`atomic_bytes` within a cell can reach storage independently in program order,
including overwritten values. The default chunk is a whole cell. Values must
be powers of two up to the cell width in bytes. Byte tearing does not depend
on the host endianness because all subsets of the aligned chunks are possible.
The model permits arbitrary cross-cell persistence order.

An explicit acknowledgment can occur once per writer. A normal return implies
acknowledgment. Recovery cannot acknowledge a new transaction. Bad indices,
extra acknowledgments and reachable graph guards are failures. This sequential
model assumes successful writes, reliable completed barriers, exclusive access
and no corruption of already durable data. It does not certify any filesystem,
driver, storage adapter or hardware. Concurrent observers, I/O errors, and
progress during infinitely many power failures are outside the model.

## State and observations

The initial disk is both visible and stable. The request alphabet is explicit
or the complete enumerable domain. Check all of the following conditions.

* The quiescent disk must recover to its current logical value.
* A completed writer exposes exactly the specified next value.
* At every earlier cut a power loss may leave any stable image consistent
  with the completed actions. After acknowledgment recovery must expose the
  specified next value. Before acknowledgment only the previous or next
  value is acceptable.
* A crash restarts on a single surviving image and discards volatile data.
  Every prefix of recovery can itself crash. Its obligation remains in
  force across any number of restarts.
* A completed recovery commits to the particular value it exposed. A later
  crash must preserve that choice, even if some writes remain pending.

At a live boundary the worklist key contains the visible image and the set
of possible stable images. A recovery key includes the surviving image and
the permitted logical results. Merging coincident media without their
obligations would lose the distinction between crashes on either side of an
acknowledgment. `repeat: true` closes the worklist over further requests
after ordinary completion and completed recovery. Otherwise only one
transaction and its repeated recovery are checked.

## Evidence and bounds

`graphc.crash/1` identifies the writer, recovery, observation and specification
closures. The verification query key includes the request and all bounds.
`finite_step` memoizes a bounded number of typed transitions by function and
concrete inputs independently of media choices. The interpreter charges
identical evaluation cost for a reused step. Remaining work uses the same
typed interpreter directly. Changing the storage model can reuse only the
unaffected computations.

`proven` requires exhaustion of the worklist within the declared model.
`disproven` includes the request, cut (number of completed actions), surviving
image at each crash and the final failed observation or guard. Trace pages
use `trace_offset`. Budgets default to 1,024 states, 16,384 transitions and
1,024 possible images at a cut. The maxima are 8,192, 65,536 and 4,096.
Exhaustion returns non-reusable `unknown`. Unsupported program effects or
types remain explicit. Changing a bound, the initial image, the alphabet or
the atomic unit changes the verification question.

The integration test executes a two-cell write-ahead journal, injects a
missing barrier, and replays a double-crash witness with separately compiled
GraphC workers. That replay checks the returned plans on those inputs. The
storage semantics are the explicit assumptions above.
