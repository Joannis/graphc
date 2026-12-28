# RFC 0174 — Standard padded Base64 byte operations

The byte codec uses the standard alphabet with required canonical padding.
The semantic operations have the memory effect and do no host I/O.

- `base64_encode` takes the result type (`bytes` or `string`) and a bytes
  source. The encoded extent is exactly four times the number of input
  triples rounded up. A text result uses compact ASCII storage.
- `base64_decode` takes a bytes or text source and produces a bytes owner
  sized exactly to the decoded length. Noncanonical input traps with an
  assertion. Failure to allocate uses the ordinary allocation guard.
- `base64_decode_into` takes an exclusive bytes destination and a source.
  Its typed Result reports the number of bytes appended or an error of
  invalid length, invalid digit, invalid padding or insufficient memory.
  Invalid input wins over capacity
  failure. A failure leaves destination contents and reservation intact.

The codec checks length before inspecting the first input scalar and reports
the first invalid digit or misplaced padding. It requires zero unused bits.
It classifies the suffix and validates the whole input before reserving
destination space. The writer copies directly to exact destination storage.
No caller-supplied pointer or unchecked alias reaches the codec.

The 3.1 standard encoding package exposes byte-returning encode and decode
operations and a checked bytes-to-bytes decode. It keeps existing release
recipes available by their original pins. Its text APIs share the same
bounded implementation. The exact byte result and validation-before-allocation
rules are part of the new release. These commands extend the semantic
operation set and worker dispatch. The build stamps invalidate artifacts
and observations compiled by an earlier release. Transfer formats are
unchanged. Runtime template comparison treats the codec command as a
trusted storage boundary and does not prove its C implementation.

## Portable specialization

On AArch64 builds with Advanced SIMD enabled by the target compiler, full
contiguous groups use NEON. Other builds and wide text use the scalar
algorithm. Validation only skips whole blocks when every lane is valid.
An invalid lane restarts classification at that block's first byte to
preserve error order. The final partial quantum uses scalar code and
no block load or store crosses the checked input or output extent.
