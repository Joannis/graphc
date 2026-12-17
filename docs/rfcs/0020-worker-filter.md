# 0020 — Restricting the execution worker after linking

Accepted. Worker transport 5 changes the reply encoding. Semantic graph and
agent wire formats are unchanged. [Protocol 6](0022-guard-sites.md) adds an
expression site to the guard reply. [Protocol 9](0044-external-calls.md)
adds a supervisor channel for brokered calls. Only that mode enables
reads on descriptor 0 after linking.

## Boundary

The [supervisor and resource limits](0004-executable-semantics.md#worker-and-limits)
apply on every supported platform. A separate process receives checked argument
slots, optional input data and compiled objects. The compiler, object cache,
authorities that sign code, dynamic loader, ORC and worker implementation remain
trusted. No agent operation accepts native bytes. Object parsing, relocation and
symbol resolution happen **before** the syscall filter. Use additional host
isolation for hostile workloads. Standalone applications and C callers run under
the calling user's authority.

`graphc version` and `graph.describe` with topic `policy` expose
`worker_isolation`. The two builds are explicit.

| Value | Configuration |
| --- | --- |
| `linux_seccomp` | Default on Linux x86-64 and little-endian AArch64. The worker must install the filter before the first function call. |
| `process` | Process separation, resource limits and a bounded protocol. Default on macOS. No syscall filter. |

The filter is a build option under control of the operator. On Linux systems
without the necessary support, a filtered build returns an isolation error on
execution. An attached test becomes non-reusable `unknown`. There is no runtime
downgrade. A developer testing a trusted fixture under a translation layer
without seccomp can explicitly configure a different build with
`-DGRAPHC_SECCOMP=OFF`. The filter setting, implementation, instrumentation
and protocol version are part of the worker identity and test query environment.
A test result obtained under one worker identity is ineligible under another.
The program object and solver identities remain independent of the worker.

## Filter

The Linux worker sets no-new-privileges on startup. It uses
[seccomp filtering](https://docs.kernel.org/userspace-api/seccomp_filter.html)
after JIT lookup and frame preparation. The
[thread synchronization option](https://man7.org/linux/man-pages/man2/seccomp.2.html)
must succeed. Check the native audit architecture before interpreting syscall
numbers. Allow only native exit, exit-group and writes to descriptor 1, the
existing reply channel. Other calls return `EPERM` and an unexpected syscall
ABI terminates the worker. A direct getpid probe must be denied before execution.
The sanitizer build additionally permits the
[signal-stack status query](https://man7.org/linux/man-pages/man2/sigaltstack.2.html)
with both halves of the first pointer equal to zero. This supports ASan's
no-return handling. No request can install a new signal stack.

The [probe test](../../tests/Integration/FilterTest.cpp) runs the production
filter in its own process. It tries a local file open, socket creation, reading
stdin, writing a different descriptor and updating the signal stack. It also
checks that the response path works.

## Reply format

The request retains the [version 4 fields](0017-input-snapshots.md) with
version set to 5. Before invocation a setup failure may return a canonical
error object with worker stamp, code, message and node. Such an object cannot
supply successful values or a guard verdict.

For evaluated replies, preallocate the complete response buffer. The prefix
is the four bytes `47 43 52 05`, then the exact expected worker implementation
stamp without a terminator. The next byte is the status.

- Zero is success. Follow with one byte for the number of cases minus one,
  one byte for the output slot width and each case's big-endian i64 slots.
  Both dimensions must match the request.
- Codes 1 through 5 mean division, assertion, depth, bounds and variant guard
  failures respectively. Follow with one byte for the zero-based case number
  and 16 bytes of function UUID. No partial values are returned.

Reject extra bytes, short packets, unknown codes and out-of-range case indices.
The parent validates each returned value against its type. The worker writes the
packet and exits directly. The implementation stamp detects mismatched binaries.
It provides no authentication or protection against a compromised worker.

## Validation

The Linux ARM64 Ubuntu 24.04 guest passed the full release and ASan/UBSan
suites with filtering. Rebuilding the same release tree with the filter
disabled and reopening a filtered release-example database executed just
two tests. Twelve records were reused. Restoring the filter reused all 14
original records without any executions.

An x86-64 Ubuntu 6.8.0-155 kernel in a local QEMU VM passed the filter probe,
worker and wire tests in both release and sanitizer builds. The release
example returned 42 and the Adler-32 example returned 300286872 for
`Wikipedia` there. The x86-64 user-space translation environment on the
same Mac rejected filter installation. The compiler reported an isolation
diagnostic and an unknown, non-reusable test outcome and refused the commit.
These are local guest results, with no inference about other kernels.
