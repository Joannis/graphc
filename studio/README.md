# GraphC Studio

Studio is a single-user desktop browser client for the local graph-mcp server.
It needs Python 3.9+, a modern browser and matching GraphC binaries on PATH.
From the repository root, after building the dev preset, try

```sh
export PATH="$PWD/build/dev:$PATH"
python3 studio/studio.py --demo
```

The demo creates a disposable retry policy in memory. Select Retry delay, run
with a failure count of 3 and inspect the expected wait. The sidebar hides
implementation details. To test a change, open Review → Advanced batch editor,
replace the value of `body` with `0`, then preview, stage and verify. Inspect counterexamples or discard.
For an existing store pass `--db /absolute/path/to/store.db` instead of
`--demo`. Use the same `--policy` or `--policy-file` as your normal launch.
Studio works on main. Refresh to see commits by other clients. Stop with Ctrl-C.

## Let an agent present in the IDE

Register a second stdio MCP server alongside graph-mcp. Use absolute paths.
The server starts one Studio window and exits when its client closes stdin.
Each browser tab has a separate presentation view. For example, in Codex:

```toml
[mcp_servers.graphc_studio]
command = "python3"
args = ["/path/to/graphc/studio/studio.py", "--stdio", "--mcp", "/path/to/graphc/build/dev/graph-mcp", "--demo"]
```

Replace the final argument with `"--db", "/path/to/graph.db"` to share a
committed store with the authoring client. The two MCP sessions have separate
drafts. The agent can use these tools:

1. Call `studio.state` with `{}` to get the current page of UUIDs, names,
   kinds, selection, view, highlights and version.
2. Call `studio.show` with an optional `id`, `view`, `highlight` array of
   loaded UUIDs and `note`. Include the `view_id` and `version` from
   `studio.state`. Choose Architecture, Dependencies, Expressions
   (function only), Evidence or Changes. For example, ask the agent to
   select Retry delay in Evidence, highlight Third failure and explain why
   three failures return 60000 ms. Send an empty note and highlights to clear.
3. Check the returned selection and view. Studio waits up to eight seconds for
   the browser to acknowledge the command. An open dialog blocks presentation.
   Acknowledgement means the UI applied the request, not that anyone saw it.

These tools cannot execute code, edit, verify, stage or commit. They expose
loaded graph names and IDs to the connected client. Treat names and notes as
untrusted data. The loopback URL contains a session secret in its fragment.
Keep it private. The browser has separate privileges including commit access.
Use only trusted databases, matching binaries and a trusted local machine.

## Explore and edit

- Drag to pan, scroll to zoom, and click the percentage to fit. Zoom in on
  a selected function in Architecture to see typed expressions. Zoom back
  out or click Architecture to return. Arrows run from dependency to consumer.
- Search by case-sensitive name substring or UUID prefix and press Enter.
  Clear the field and press Enter for all nodes. The canvas uses the current
  page of up to 64 bindings. Cross-page edges are omitted. Other reports show
  the first MCP page. Inspect the complete proposed operations before staging.
- Green indicates cached proof evidence, blue passing tests, amber incomplete
  or unknown evidence, red failure and grey unchecked. Inspect individual
  evidence and assumptions before relying on a result. Verify checks the
  current snapshot or draft. Replay reruns concrete arguments in the current
  view. It is not a recorded instruction trace.
- The Inspector shows an active function assignment on a committed view.
  Use Show pseudocode to read a function's operations on demand.
- Open Evidence to inspect engineering budgets. Use Compare performance to measure
  a baseline and candidate under the same argument array. GraphC reports any
  candidate it cannot prove equivalent.
- Click a revision to compare it to the current view. Timeline results are
  transient. Review accepts a graph.preview batch with changes and optional
  refs. Stage rechecks the digest in this session. Commit separately runs
  GraphC's normal policy gates. Discard drops the whole Studio draft.
- Use Cmd/Ctrl-K for local commands such as `find Backoff`, `impact`,
  `run [3]`, `verify`, `evidence` and `review`. Optionally pass
  `--agent /absolute/path/to/trusted-program`. Other prompts then invoke
  that program with a JSON object containing prompt and node on stdin.
  It must print a batch JSON object to stdout within 120 seconds. Review
  the returned text before previewing it. This executable has your normal
  OS privileges and controls where the input goes. No model is bundled.
- Integer literals outside JavaScript's safe range appear as decimal strings
  in reports. Edit and run requests preserve the original numeric JSON text.

## Tests

With graph-mcp and graph-runner on PATH, run `python3 studio/test_studio.py`.
The suite uses disposable stores. For the optional DOM integration test, run
`node studio/test_ui.cjs` with jsdom available to Node. It exercises the real
MCP backend through pipes and simulates browser presentation requests.

For a real browser run, install Playwright locally and set `CHROME` to a
compatible browser binary if Playwright's own Chromium is unavailable. Use
a store from the offline workflow demonstration and a copy of its policy
with a deliberately failing latency bound, then run:

```sh
node studio/test_browser.cjs /absolute/path/to/workflows.sqlite \
  /absolute/path/to/failing-policy.json /absolute/path/to/screenshots
```
