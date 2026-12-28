# Finite floating-point proofs

The symbolic verifier can discharge a binary64 finiteness guard from an
inclusive magnitude bound. It reads bounds from the current path, intersects
known facts at joins, and propagates bounds through round-to-nearest addition
and multiplication. If a bound cannot be established or its result is
nonfinite, the solver still checks the original guard. Native execution keeps
its existing floating-point checks and error ordering.

The native solver can project a postcondition through a bounded decision tree
in the result. Each projected branch retains the corresponding condition. The
SMT-LIB exporter emits the original postcondition because Z3 simplification
can introduce terms outside the portable printer's supported operations.

The internal solver identity records the versions of bounds and projection.
The SMT-LIB query identity records the bounds version. The versioned identities
keep old cached evidence and scripts from standing in for the new queries.
