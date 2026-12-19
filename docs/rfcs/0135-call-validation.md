# RFC 0135 — Check ordered external calls through the worker ABI

## Scope

CPU translation query revision 7 supports inline external operations.
The checked signature pins each capability and its parameter and result
types. The reference is the [existing behavior semantics](0108-application-behavior.md)
with one independent, arbitrary well-typed result for each dynamically
reached call. A translation proof compares only the caller's behavior
given those replies. It establishes no permission, provider availability,
health, speed or conformance. The report sets `provider_checked` to false.

## Method

Compute the ordinal of each reference call from the number of earlier
active calls. For every external operation interpreted in the candidate
IR or object, resolve the origin node and expression site against the
candidate's checked call graph. Check the exact input and output widths
and all four words of the capability key. Load the flattened argument
words from the actual scratch frame. Compare the operation and every
argument bit to the active source call at the same ordinal. On agreement
write the corresponding reference reply into the caller's scratch frame.
No result is assumed for a divergent request. Require the total call
count to agree, including paths that subsequently reach a guard. A
failure in the external system is outside the returned-reply model.
Equal prefixes alone do not prove provider recovery or eventual completion.

LLVM calls may use only a private fixed-size aligned allocation in the
current frame. Merge its defined words at control-flow joins. On the CPU
require an aligned span inside the caller's stack allocation and apply the
platform's volatile register clobbers. Calls use the same little-endian
argument slots and big-endian metadata words as the isolated worker.
Assume the broker checks typed calls and returns canonical slot values.
Keep the explicit instruction, path and loop budgets and bound checked
source sites to 4096, expanded reference calls to 256, candidate paths
to 1024 external frame comparisons and comparison work to 131072 words.

## Evidence

A divergent call reports `external_call` with a zero-based `call_index`,
the source `graphc.replay/1` transcript and the lowered operation and
argument words, or null when the lowered call is missing. A differing
return or guard includes the same transcript. Invalid metadata, reads
of undefined scratch or an outstanding invalid key cannot authorize
publication. Mark cases without a canonical witness as non-reusable.
A caller can replay the transcript in the existing worker. Live execution
still requires an explicit grant.

[Mutation tests](../../tests/Verification/Translation.cpp) change the
scratch payload, width and operation identity. [Integration tests](../../tests/Integration/call_validation.py)
exercise all CPU targets at two optimization levels, loops, lazy calls,
reordering, nested operands, composite values, the first guard and
replay through an enforced publication policy.
