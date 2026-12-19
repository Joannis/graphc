# RFC 0148 — Account for expanded application analysis work

The checked HTTP interface validates a header cursor against the original
request. Applications that parse and inspect multiple headers can now
exceed the original 100,000 expression traversal limit. The limit bounds
verification work. Raising it gives no additional runtime authority.

## Application policy

An optional positive integer `analysis_visits` in the obligations object
selects a limit up to 250,000. The default stays at 100,000 and maximum
nesting stays at 192. This matches the upper bound of the independent
resource checker for expanded visits. Existing policies and link receipts
retain their digests. A changed policy needs review, including the operator
pin on a checked native link. The success report includes `analysis_visits`
when requested, measured as the cost of the corresponding direct traversal.

## Incremental checks

The direct walk charges each expression, including a new traversal of a
loop step when the inferred accumulator classifications grow. The tracked
shape query computes structural visits using the hard upper bound. Each
application compares that cost to its own policy before using the transfer
summary. A transfer carries its additional visits through the ordinary
boundary record. Calling a helper during a repeated traversal also charges
its structural cost, obtained from the shape query only in this case.
The entry checks structural and additional visits together.

A cache hit is charged the same analysis cost as the corresponding cold
walk. The report's execution counters still reflect only actual work.
Obligation summary query version 4 identifies the new transfer encoding.
Changing a visit limit does not require rebuilding the transfer or the
compiled function. A changed helper with an identical transfer can
invalidate a consumer's budget through the independent shape dependency.

## Validation

Tests exercise the exact budget, one below it, out-of-range values and a
classified fold whose second traversal calls a helper. Each valid policy
is checked on cold, warm and cache-disabled paths. A helper edit retains
the original transfer while increasing the visit cost. Neither policy
permits unbounded traversal or turns an incomplete check into evidence.
