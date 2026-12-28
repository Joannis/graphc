# RFC 0168 — Offline voice workbench

The [WendyOS example](../../examples/voice-workbench/) lets a local operator
draft an application spec with a speech interface and approve a build from
the edited spec. The example uses GraphC's existing transaction, tested policy,
worker and browser artifact formats. The compiler, query keys and stores are
unchanged.

## Authoring and publication

The speech interface records short turns. The workbench transcribes audio and
uses a private Unix socket for a local inference server
running as a separate process. The model produces a conversational reply and
an editable spec. The voice path writes transient audio in a temporary
directory and discards it at the end of the turn.

An explicit operator action submits the spec. For generic browser apps, the
build request produces one typed, effect-free GraphC expression, example
arguments and expected values, and three browser source strings. The launcher
checks the response limits, types, allowed operators and test cases. It writes the function and cases
to a private store under the existing specification-change authority. GraphC
runs the tested policy with a fresh cache in its native worker. The launcher
then links WebAssembly and checks those cases through GraphC's browser adapter
in a separate Node process. Candidate JavaScript is syntax-checked without
execution in the authoring service.

A successful build publishes an immutable version directory and atomically
replaces the pointer to the current preview. Rejected proposals remain in
temporary storage until cleanup. Browser artifacts, the GraphC input batch and
the approved spec stay together in the private workbench volume. The source
record uses `graphc.voice-workbench.source/1` and is specific to this example.

## Fractal display and goal verification

Dory can select the built-in `fractal` proposal with a title and an initial
Mandelbrot or Julia view. The trusted template supplies the GraphC kernel,
test vectors and browser assets. A worker computes tiles of 32 pixels using
a fresh instance of the verified WebAssembly artifact for each call. The
browser animates the palette and requests a new field on zoom or set changes.
For generic zero-argument functions, equivalent cases count as one check.
The launcher rejects conflicting expectations for the same arguments.

The Pi `/goal` extension accepts the operator's approved spec and uses the
same local console API and publication checks as the workbench. It records
the submitted job, attempts and acceptance evidence on the workstation in
`graphc.pi.goal/1`. It marks a goal complete only after testing the exact
published preview in a separate browser. The built-in fractal check observes
rendering, animation and keyboard switching. Other goals can supply a trusted
local acceptance script. The extension supports pausing, resuming and a
bounded set of automatic attempts. Pausing the workstation monitor lets an
already submitted Jetson build finish.

## Trust boundaries

The workbench requests WendyOS operator-approved admin, build, GPU, audio and
display entitlements. Model output receives no host grants. The authoring
service passes no native providers, external sites, shell commands or live
capabilities through its GraphC path. On Linux, compiler and browser
verification subprocesses run as an unprivileged user with capabilities
removed. GraphC retains its isolated worker for native execution.

The console and generated browser application use separate loopback origins.
Console mutations require the console origin and a session token. The preview
serves a fixed set of browser artifact names and applies a content security
policy. The preview has no access to the authoring API, private proposal data
or device credentials through the workbench. Its JavaScript executes only in
the operator's browser and GraphC WebAssembly runs in a browser worker.
The optional workstation relay uses the operator's authenticated WendyOS
container session and binds the same two ports on workstation loopback.
The Pi extension uses the operator's loopback session and gains no device
entitlements. Custom acceptance scripts run with the workstation user's
permissions and are selected explicitly by the operator.
The deployment relies on the operating system and browser boundaries, and on
the operator's local account and chosen browser. Application tests are
observations of named cases and do not establish completeness of the
model-written spec or coverage of unrelated behaviors.
