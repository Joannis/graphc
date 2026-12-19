# RFC 0120 — Verified additions to a package export

## Upgrade compatibility

RFC 0049 allows an upgrade to retain every previous commitment while
adding guarantees. Comparing entire descriptors rejected the 2.4.0
releases in RFC 0113 even when the old descriptor was a strict subset.
During an explicit update project each proposed export back to its old
contract IDs and compare that descriptor exactly. A missing or changed
pin, function, signature, classification, public name or default entry
still blocks the upgrade. Verify every added pin as a contract on the
same function under the launch policy. Report the obligation, revision
and proof digest in `compatibility.added_guarantees`. A new conditional
guarantee adds no precondition to an old claim. A consumer using it must
establish its domain independently.

Preserve exact import checks against the full selected descriptor,
including new contracts. Consumers importing the old descriptor need a
compatible release of their own. Continue checking every affected
implementation for unconditional equivalence, including failure behavior.
The review already binds the complete candidate graph, lock and policy.
The review domain, artifact and installation formats are unchanged.

## Signed multiplication check

The bundled 2.0.0 duration operations tested multiplication overflow by
dividing the wrapped product back by the input. Their 2.4.0 replacements
test the exact signed interval first. Direct bit-vector comparison of
these expressions could exhaust the solver budget.

After evaluating both operands and retaining all guards, the symbolic
translator recognizes a signed i64 equality `wrap(x*c)/x == c` only for
identical terms and a positive constant c. Where x is nonzero this holds
exactly on the interval from truncating MIN/c through MAX/c. Within the
interval the product is exact. Outside it the wrapped product has the
wrong sign or its magnitude is too small to produce c. At zero, division
is still a fault. The SMT bit-vector value of zero divided by zero is
all ones and cannot equal a positive signed factor. No arithmetic or
guard in generated code changes. The symbolic query version stamps include
the translator source. A previous inconclusive result cannot authorize
publication.

## Acceptance

The project test rebuilds the exact historical 24-release catalog, checks
its original eight-package lock, previews an upgrade and commits the
reviewed result. The preview needs three equivalence proofs and seven new
contract pins. The test checks compilation and test execution counts,
including work for each superseded conversion. Unit tests compare cold,
warm and uncached evidence and reject false, removed and changed pins.
The equivalence suite covers zero, both overflow directions, different
divisors and factors from one through the signed maximum.
