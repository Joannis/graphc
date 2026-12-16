# 0027 — Declarative publication policies

Accepted for local launch policy version 1. This is an operator input
outside the graph. The policy asks for existing kinds of evidence.
Individual query and evidence identities have no dependency on the
path, formatting or selection of policy.

## Declaration

The launcher accepts either `--policy NAME` or `--policy-file FILE`.
A file is one strict UTF-8 JSON object, at most 1 MiB. Unknown fields,
unsupported versions, duplicate keys, repeated requirements and malformed
identities fail before opening the database. The native entry point is
[EvidencePolicy::parse](../../include/graphc/Verification/Policy.h).
Use its result as `SessionOptions::policy` or pass it to `verify`.

```json
{
  "format": "graphc.policy/1",
  "require": ["contracts_verified", "reproducible_artifact"],
  "subjects": {
    "20000000-0000-4000-8000-000000000002": ["integration_tests_passed"]
  },
  "pins": {
    "20000000-0000-4000-8000-000000000004": "1ec84d876c62511c6cacb79bc9da3990975dad6a38e4dd64c2897b777628a648"
  }
}
```

`format` and `require` are mandatory. Other fields are optional.
The baseline always checks types, effects, protected exports and **every**
attached test, contract and proof. No requirement can turn a baseline
check off. A failing or inconclusive obligation denies publication even
when that obligation is absent from the file.

| Requirement | In `require` | In a `subjects` entry |
| --- | --- | --- |
| `type_checked` | All functions, mandatory | Unavailable |
| `effects_checked` | All functions, mandatory | Unavailable |
| `unit_tests_passed` | At least one unit test on every function | At least one on that function |
| `integration_tests_passed` | At least one integration test in this view | At least one on that function |
| `contracts_verified` | At least one proven contract on every function | At least one on that function |
| `reproducible_artifact` | Reproduce every function's native object | Unavailable |

A subject key is a function UUID and its requirement list must be
nonempty. A property or fuzzing obligation cannot satisfy a unit test
requirement. An [integration test](0009-release.md) declares a subject
with a call edge to another function. Passing that test establishes the
observed example only. Global coverage and reproduction requirements in a
custom declaration reject a view with no functions.

`pins` maps a test or contract UUID to its exact local revision digest.
A metadata rename preserves the pin. Changing an expectation, assumption,
precondition or [invariant](0026-loop-invariants.md) breaks it. A proof
request contains only a contract UUID, so pin the contract directly.
Use `public_interface` with the digest from `graph.exports` to require a
nonempty, exact [export table](0024-public-exports.md). This also protects
signatures and the default entry. Pinning a contract by itself leaves
the subject's signature outside the pin. A coverage rule by itself cannot
identify a particular theorem. Review and pin the specifications that matter.

## Enforcement

The server reads the file once at launch. Tool requests cannot supply file
paths, replace the declaration or choose a weaker policy. Even specification
editors must meet the configured publication policy. They can stage and
inspect a draft that fails the check. `graph.requirements` lists the global
requirements and pages through subject rules followed by revision pins, in
UUID order within each group. The optional `id` filter only changes that
listing. A scoped verification by `id` carries a target and no policy.
Only a complete check of the draft authorizes `graph.commit`.

The CLI enforces the same declaration on apply, verify, snapshot import,
build, run and signed cache export. A module selection checks exactly the
projected bindings. Composition checks the entire proposed destination.
Missing subjects, stale pins or interface mismatches stop policy resolution
before running any test on that view. With reproduction enabled, build
and run compare the objects actually selected for emission or worker
execution against the reproduced digests, including transitive callees
and cache-disabled recomputation.

The policy gates publication and explicitly selected CLI operations.
It does not restrict inspection, compilation or isolated execution of
uncommitted drafts. Local database owners and the launcher remain trusted.
Protect the policy file, binaries, database and CI configuration outside
the authoring session. Changing a file alongside unreviewed code cannot
establish an independent review boundary.

## Identity and reuse

Custom reports include `policy_digest` and use the label `custom`.
Hash the normalized declaration with the domain `policy` and canonical
graph encoding. Materialize empty subject and pin objects. Include both
mandatory checks, list checks in table order, sort UUID keys and preserve
the optional interface digest. The same requirements give the same digest
across JSON formatting and array order. Built-in reports keep their
existing names.

The resolver checks the declaration on every invocation. It reuses valid
observations through ordinary dependency validation. A policy digest is
neither an attestation nor a cached pass. Signed export only reads existing
evidence. The consumer must select and independently enforce its policy
after [import](0008-cache-exchange.md).

The [example policy](../../examples/release-policy.json) is applied in
[CI](../../.github/workflows/ci.yml). The [C++ tests](../../tests/Verification/Policy.cpp)
and [transport tests](../../tests/Integration/policy.py) cover missing rules,
protected edits, stronger requirements over an existing cache, failed
import and export, and a new implementation preserving the pinned theorem.
