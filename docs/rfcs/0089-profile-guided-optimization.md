# RFC 0089 — Profile-guided implementation selection and specialization

## Decision

`graph.profile` runs the requested workload on a native entry, up to four
alternative function IDs and at most one hot-value specialization. Supply
1–256 typed argument rows. Repeating rows weights them. The program must
be pure, acyclic, inline and free of task groups or external operations.
Up to 256 functions and 16 MiB of typed program are expanded. Existing
resolution and package checks still apply.

The default hot path uses a Boolean or integer argument whose most
frequent value accounts for at least 60 percent of rows. A request can
select the argument, change the minimum or turn specialization off. The
generated entry tests the argument, substitutes the literal only at
expression positions in the hot arm, simplifies decided branches and
zero-trip folds, and retains the original body in the cold arm. Cloning
the chosen body avoids an extra stack level. A structurally identical
interface alone never authorizes a replacement.

## Proof and observation

`profile_equivalence` (revision 1) uses the existing symbolic relation
checker on the complete typed bodies and their dependencies with the
unconditional domain. A reusable proof of equal returns and first guard
behavior is mandatory before timing a candidate. Unsupported, disproven
and unknown outcomes exclude it. Collected results must also agree with
the baseline on all supplied inputs. The proof covers graph semantics.
Location IDs in clones and physical execution times can differ.

An explicit `graph-runner --profile` request extends the ordinary v13
header with a positive repetition count. The ordinary decoder still
rejects extra fields. In profile mode the worker accepts pure inline
calls only, at most 1,048,576 calls per sample. It warms one batch,
then sends an initial barrier and seven sample barriers. Each frame
contains `GCT` followed by byte 1, the worker recipe stamp and a
consecutive phase byte (0 through 7). The supervisor responds with the
four-byte profiling magic, under the same deadline. The worker's filter
permits this exchange on the supervisor socket. All clock reads take
place in the supervisor. Measurements exclude compilation, process
startup and linking. They include synchronization, loop overhead and
scheduling noise. A final untimed batch produces the ordinary checked
reply. Missing or malformed barriers, guards, timeouts and invalid
frames cannot produce a successful measurement.

`graphc.profile/1` contains the target, processor, worker identity,
subject, input digest, repetitions, result digests, sample durations
and medians. A selected hot value and its frequency are deliberately
visible. Consider sensitivity before persisting a profile. No cache hit
counts as a live measurement. `profile_binding` (revision 1) depends on
the typed closure and compiled object of each reachable function.

## Reproducible selection

`graph.optimize` takes the recorded profile. A supplied digest must
match. The latency objective chooses the lowest median with at least a
five percent improvement by default. Ties prefer the first candidate,
with the baseline first. The hot_path objective deliberately chooses
the observed specialization independent of timing. If there is no
eligible improvement the result is unchanged. All samples are untrusted
performance hints. They can influence the ranking and can never
establish a bound or replace a correctness check.

A selected function and a protected `graphc.optimization/1` environment
form an ordinary reviewable transaction. `check_optimization` (revision
1) recomputes the selection, matches the target and runtime, reconstructs
the entry and checks its body, selected and baseline bindings and proof.
Builds revalidate reachable pins without consulting live timing. A
different processor, backend, optimization level, worker or selected
closure requires a new profile. Unrelated bodies and previously excluded
competitors do not invalidate a committed choice. Remeasuring the same
specialization may propose a revision-guarded update to its manifest.
Published historical snapshots retain their earlier profiles.
