# RFC 0133 — Serve pinned decisions across a rolling activation

## Invocation

Run `graphc deploy serve NODE --fleet FILE --decision ID
--listen 127.0.0.1:0` with the launch flags from
[RFC 0132](0132-deployment.md). Before opening the listener, check
the named active decision, its retained quorum, the fleet and the
installed plan under local policy. Report the bound address, member,
epoch, decision and review counters to stdout. This startup check
executes zero requests. The operator does not supply a signing key.

Use the [loopback listener](0122-live-listener.md) with a distinct
`graphc.replica/1` protocol. Each complete JSON line contains `decision`,
`args` and optional byte `input`. Each admitted request reads the current
head of the local activation journal. The startup pin does not lock the
listener to its first generation. A different operator process can
activate a successor while the listener remains available.

Validate the local decision, receipts and reviewed object set on each
invocation. Run the program in its own bounded worker. Expose `ok`,
`decision`, `epoch`, `member`, the application `result` and optional
`output` to a successful caller. A rejected request includes only
`ok: false` and a diagnostic code. A decision mismatch returns
`conflict`. Do not retry on a different generation implicitly. The
client may route to another replica of its selected decision. A
disconnect can lose a reply. This stateless protocol has no persistent
request receipts or delivery guarantee.

## Administration

Operator stdin accepts `{"status":true}`, `{"pause":true}`,
`{"pause":false}` or `{"drain":true}`. Recheck readiness when reporting
status. No peer can submit an operator request. All installations,
activations and rollbacks use the separately invoked deployment commands.
Use the listener's existing connection, byte, I/O and drain bounds.
The response limit applies to the whole encoded response including
binary output. Keep the listener on a trusted host. A decision pin is
public metadata and provides no client authentication.

[The integration test](../../tests/Integration/replica_listener.py)
keeps three replicas connected through a rolling update, disconnection
and rollback, races calls against activation, restarts a replica and
checks binary results, stale pins, failed calls and operator separation.
