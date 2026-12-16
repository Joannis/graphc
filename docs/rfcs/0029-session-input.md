# 0029 — Bounded input uploads and worker pipelines

The request limit is 1 MiB. An executable with the input effect accepts
a complete immutable snapshot of up to 16 MiB. Agents need to deliver
those bytes without granting the compiler access to paths or streams.

## State and protocol

`graph.input` operates on one `Session`. The session retains at most one
partial upload and one completed input, each bounded to 16 MiB. The
existing output limit is independent. Closing the session drops all three.
Use an MCP connection, a native session or `graphc session DB` for the
whole exchange. Each one-shot CLI invocation starts a new session.

1. Supply total decoded `bytes` and the first `data` chunk. Optionally
   supply `expect_digest`. Chunks are UTF-8 strings or hex objects just
   like inline input. Use at most 262144 decoded bytes per chunk and
   keep the encoded request within the frame limit. Hex is convenient
   for arbitrary binary data, including bytes split inside a UTF-8
   sequence. An empty chunk is legal only for a complete zero-byte input.
2. An unfinished response includes `complete: false`, the total size, a
   random `upload` UUID and the next required byte offset `next`.
   Continue with `upload`, `offset` and `data`. Chunks are strictly
   sequential. A rejected chunk cannot advance the offset. A valid new
   start supersedes the pending upload.
3. At exactly the declared length GraphC returns `complete: true`, the
   total `bytes` and the BLAKE3 `digest` in the `input-bytes` domain.
   Completion consumes the handle. Failure of an optional digest check
   discards the attempted input. The prior completed input remains
   available until a successful replacement.
4. Use this digest as `input_digest` on `graph.execute` in place of
   `input`. The session checks it against its current completed snapshot.
   The same input can serve many executions or a batch of arguments.
   The digest cannot retrieve a blob from the persistent store.

An alternative single call, `graph.input` with `output_digest`, copies
one full output from the last successful execution, including the bytes
beyond its preview. Do this before the next execution attempt, which
clears the output slots. An optional `expect_digest` still checks the
input domain. Output and input digests of the same bytes differ.
The transfer does not implicitly give either function extra capabilities.

Inputs and outputs are buffered. Chunk delivery does not change program
semantics, effect declarations, compiled code, verification evidence or
the worker ABI. A transient upload creates no graph nodes or persistent
test results. To keep an input explicitly, call [graph.fixture](0030-fixtures.md)
in a transaction. A program that reads stdin directly can also use
`graphc run DB --stdin`.

## Example

[The pipeline](../../examples/pipeline.py) uploads binary input, invokes
the Base64 encoder, feeds its output to Adler-32 by reference and reports
the checksum. It pins the same commit for both executions. Only a bounded
preview of the intermediate result travels back through MCP. The client
implementation is [Client.upload](../../examples/agent.py). The
[integration test](../../tests/Integration/upload.py) adds malformed
requests, stale references, independent sessions, a binary echo and an
optional comparison with Python's Base64 and zlib implementations.

```sh
work=$(mktemp -d)
printf GraphC | python3 examples/pipeline.py --bin build/release --db "$work/pipeline.sqlite"
printf 'a second input' | python3 examples/pipeline.py --bin build/release --db "$work/pipeline.sqlite"
python3 tests/Integration/upload.py --bin build/release --extended
```
