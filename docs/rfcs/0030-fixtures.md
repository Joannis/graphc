# RFC 0030 — Persistent binary test fixtures

Agents can turn a [session upload](0029-session-input.md) into a test
input or expected output. Tests keep their small reference in the graph.
Many tests can pin the same bytes across branches, restarts and machines.
Use inline text or hex for small cases.

## Authoring

With a completed upload and a draft, call `graph.fixture` with `tx` and
`input_digest`. Optional fields are `id`, `name` and `metadata`. The call
stages new constants together, failing on any UUID collision. It returns
the root summary, `bytes`, `chunks` and a `reference` with exactly two fields
`{"fixture": "<root UUID>", "digest": "<input-bytes digest>"}`. As with
`graph.extract`, use a separate call in the same transaction as the edits.

Pass this reference to `graph.execute` or `graph.add_test` in the `input`
field. A unit or integration test of a writer can supply a reference for
`expected_output`, independently of its input. Use `graph.query` on a
fixture root with `fields: ["resources"]` to discover its size and digest.
Ordinary `graph.execute` calls using a saved reference require no upload.
An ephemeral `input_digest` alone cannot fetch stored bytes.

Run this example with Python from the repository root after building the
dev preset. It creates a 1 MiB case with a separate zlib oracle, then
reopens the store in a second process.

```python
from pathlib import Path
import json
import sys
import tempfile
import zlib

sys.path.insert(0, "examples")
from agent import Client

binary = Path("build/dev/graph-mcp")
program = json.loads(Path("examples/adler32.json").read_text())
subject = program["changes"][0]["args"]["id"]
data = bytes(range(256)) * 4096
with tempfile.TemporaryDirectory() as work:
    db = Path(work) / "case.sqlite"
    with Client(binary, db, "-O2") as agent:
        tx = agent.call("begin")["tx"]
        agent.call("batch", tx=tx, **program)
        digest = agent.upload(data)
        item = agent.call("fixture", tx=tx, input_digest=digest, name="all-bytes")
        ref = item["reference"]
        agent.call("add_test", tx=tx, subject=subject, input=ref,
                   args=[], expected=zlib.adler32(data))
        agent.call("commit", tx=tx)
    with Client(binary, db, "-O2") as agent:
        report = agent.call("verify", verbose=True)
        assert report["stats"]["query_executions"] == 0
        result = agent.call("execute", id=subject, args=[], input=ref)
        assert result["result"] == zlib.adler32(data)
        print(item["chunks"], result["result"])
```

See the [integration test](../../tests/Integration/fixtures.py) for a
shared input and expected output, failed draft edits, signed transfer and
independent revalidation with `--no-cache`. Add `--extended` for 16 MiB.

## Graph format

- A root is a Constant with payload
  `{"format":"graphc.fixture/1","resources":{"bytes":N,"digest":H}}`.
  N ranges from 0 to 16777216. H is the GraphC BLAKE3 hash of the raw
  bytes in the `input-bytes` domain, including for expected outputs.
  Observed output digests retain the separate `output-bytes` domain.
- Split consecutive bytes at 262144-byte boundaries. Only the last part
  may be shorter. Empty fixtures have no parts. Part i, starting at zero,
  has UUID `NodeID::named("graphc.fixture/1/" + root.str() + "/" + decimal(i))`.
  Use unpadded ASCII decimal. The root has one resource edge to each of
  those 0–64 IDs. Recover order by index, independently of sorted edges.
- Each part is a Constant with no dependencies and payload
  `{"format":"graphc.chunk/1","resources":{"hex":"..."}}`. Use lowercase
  hexadecimal, two digits per byte. The encoding fits existing graph and
  wire limits without extending the scalar value format. Different
  logical slots with identical bytes can share one immutable revision.
- A test has one implementation edge to the subject and a resource edge
  to each distinct referenced root. Both roles retain their pins even if
  the target UUID is the same. A component containing the test carries
  the transitive data as well as the executable closure.

## Validation and retention

The [C++ builders](../../include/graphc/Runtime/Fixture.h) produce nodes
and parse pins. Staging a test checks the descriptor and edges. A
`fixture` query tracks the root and every part, enforces size, encoding,
kind and dependency shape, then checks the assembled digest. A consumer
checks its own pin before use. A matching cached test can validate query
fingerprints without loading the raw fixture blob. A changed pin changes
the test revision. Data has no effect on the subject's object identity.
Generic constants remain opaque until used as fixtures.

Existing tests and constants require specification access to edit their
semantics. A test policy can pin the test revision, which covers both
references. Replacing the bytes behind a retained pin fails verification.
A metadata rename alone changes neither data nor evidence.

**Treat saved fixtures as disclosed to every graph and cache reader.**
The graph stores hex data and the query cache can store the raw bytes.
Snapshots, history, SQLite backups, signed cache batches and components
may carry this data. A signature provides no confidentiality. Even a
draft can populate local query blobs when evaluated. Aborting a draft,
removing a node or clearing the query cache does not securely erase data.
Keep sensitive inputs transient or use only authorized storage and peers.
