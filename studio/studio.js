const $ = (id) => document.getElementById(id);
const token = location.hash.slice(1);
const json = (x) => JSON.stringify(x, null, 2);
const views = [
  "Architecture",
  "Dependencies",
  "Expressions",
  "Evidence",
  "Changes",
];
let data,
  nodes = [],
  selected,
  info,
  view = views[0],
  tab = "Inspector",
  marks = [],
  offset = 0,
  query = "",
  change,
  busy = false;
let zoom = 1,
  x = 0,
  y = 0,
  width = 1,
  height = 1;
const historyLog = [];
const name = (n) => n.name || n.id.slice(0, 8);
function el(tag, text, cls = "") {
  const e = document.createElement(tag);
  e.className = cls;
  if (text != null) e.textContent = text;
  return e;
}
function bufferText(value) {
  const size = 160;
  const text = typeof value === "string" ? value : value?.hex;
  if (typeof text !== "string") return "Unavailable";
  return (typeof value === "string" ? "" : "Hex · ") +
    (text ? text.slice(0, size) + (text.length > size ? "…" : "") : "(empty)");
}

function pseudocode(body, label) {
  let remaining = 1200;
  const infix = new Map([
    ["add", "+"], ["sub", "−"], ["mul", "×"], ["div", "÷"], ["rem", "%"],
    ["eq", "="], ["lt", "<"], ["le", "≤"], ["gt", ">"], ["ge", "≥"],
    ["and", "and"], ["or", "or"],
  ]);
  function render(term, depth = 0) {
    if (--remaining < 0 || depth > 64) return "…";
    if (!Array.isArray(term)) return readable(term);
    const [op, ...operands] = term;
    const next = (value) => render(value, depth + 1);
    const companion = (i) => next(operands[i]);
    if (op === "arg" || op === "local") return op + " " + operands[0];
    if (op === "if")
      return "if " + companion(0) + " then " + companion(1) + " else " + companion(2);
    if (op === "let")
      return "let local 0 = " + companion(0) + " in " + companion(1);
    if (op === "call")
      return label(operands[0]) + "(" + operands.slice(1).map(next).join(", ") + ")";
    if (op === "assert")
      return "require " + companion(0) + " before " + companion(1);
    if (infix.has(op) && operands.length === 2)
      return "(" + companion(0) + " " + infix.get(op) + " " + companion(1) + ")";
    const operation = typeof op === "string" ? op.replaceAll("_", " ") : "expression";
    return operation + "(" + operands.slice(0, 64).map(next).join(", ") +
      (operands.length > 64 ? ", …" : "") + ")";
  }
  return "return " + render(body);
}

function group(...children) {
  const e = el("section");
  e.append(...children);
  return e;
}
function btn(label, action, cls = "") {
  const b = el("button", label, cls);
  b.onclick = () => task(action);
  return b;
}
function raw(value) {
  return el("pre", json(value));
}
function fold(label, value) {
  const e = el("details");
  e.append(el("summary", label), raw(value));
  return e;
}
function show(title, ...contents) {
  $("title").textContent = title;
  $("sheet").replaceChildren(...contents);
  $("modal").showModal();
}
function note(text) {
  $("note").textContent = text;
  $("note").hidden = !text;
}
$("note").onclick = () => note("");
$("close").onclick = () => $("modal").close();
async function task(fn) {
  if (busy) return;
  busy = true;
  $("status").textContent = "Working…";
  try {
    await fn();
  } catch (err) {
    if ($("modal").open) $("sheet").prepend(el("pre", err.message));
    else note(err.message);
  } finally {
    busy = false;
    $("status").textContent = data
      ? "●  Local  ·  " + data.policy.policy
      : "Disconnected";
  }
}
async function rpc(op, params = {}) {
  const response = await fetch("/rpc", {
    method: "POST",
    headers: { "X-Studio": token, "Content-Type": "application/json" },
    body: JSON.stringify({
      op,
      version: data?.version,
      id: selected,
      ...params,
    }),
  });
  if (response.status === 403)
    throw Error("Open the full URL printed by Studio.");
  const result = await response.json();
  if (!response.ok) throw Error(result.message);
  return result;
}
function log(title, result) {
  historyLog.unshift([title, result]);
  historyLog.length = Math.min(30, historyLog.length);
  timeline();
}
function timeline() {
  $("events").replaceChildren(
    ...historyLog.map(([t, r]) =>
      btn(t, () => show(t, fold("Advanced details", r))),
    ),
    ...data.history.items.map((n) =>
      btn("Revision " + n, async () => {
        change = await rpc("diff", { from: n });
        setView("Changes");
        show("Changes since " + n, raw(change));
      }),
    ),
  );
}
function status(n) {
  const s = n.statuses;
  if (s.some((v) => ["failed", "disproven"].includes(v))) return "failed";
  if (!s.length) return n.evidenceTotal ? "unknown" : "unchecked";
  if (
    s.length < n.evidenceTotal ||
    s.some((v) => !["proven", "passed"].includes(v))
  )
    return "unknown";
  return s.includes("proven") ? "proven" : "passed";
}
function dot(n) {
  const d = el("i", null, status(n));
  d.title = n.statuses.join(", ") || "Unchecked";
  return d;
}
const icon = (k) =>
  ({ function: "ƒ", contract: "◇", test: "△", expression: "∗" })[k] || "⬡";
function list() {
  const root = $("nodes");
  root.replaceChildren();
  for (const kind of new Set(nodes.map((n) => n.kind))) {
    const rows = nodes.filter((n) => n.kind === kind);
    root.append(el("h3", kind.toUpperCase() + "   ·   " + rows.length));
    for (const n of rows) {
      const b = btn("", () => select(n.id), n.id === selected ? "active" : "");
      b.append(el("em", icon(n.kind)), el("span", name(n)), dot(n));
      b.title = name(n);
      root.append(b);
    }
  }
  const p = $("pages");
  p.replaceChildren();
  if (offset) p.append(btn("‹", () => load(offset - 64)));
  p.append(el("small", nodes.length + " of " + data.graph.total));
  if (data.graph.next != null) p.append(btn("›", () => load(data.graph.next)));
}
async function load(start = offset) {
  const next = await rpc("load", { text: query, offset: start });
  data = next;
  offset = start;
  change = data.review || data.staged;
  marks = [];
  nodes = data.graph.items.sort(
    (a, b) =>
      (b.kind === "function") - (a.kind === "function") ||
      name(a).localeCompare(name(b)),
  );
  $("branch").textContent =
    "⑂  main   /   " +
    (data.staged
      ? "Draft"
      : data.review
        ? "Preview"
        : "Revision " + data.version[0]);
  $("review").textContent = data.staged
    ? "Review draft"
    : data.review
      ? "Review preview"
      : "Review";
  timeline();
  const target =
    nodes.find((n) => n.id === selected) ||
    nodes.find((n) => n.name === "Retry delay") ||
    nodes[0];
  await select(target?.id, true);
}
async function select(id, reset = false) {
  if (id && id === selected && info && !reset) return;
  if (id && !nodes.some((n) => n.id === id)) {
    query = id;
    $("find").value = id;
    selected = id;
    return load(0);
  }
  const detail = id ? await rpc("inspect", { id }) : null;
  selected = id;
  info = detail;
  if (view === "Expressions" && !info?.expressions) view = "Dependencies";
  list();
  inspect();
  draw(reset || view === "Expressions");
}
function inspect() {
  $("tabs").replaceChildren(
    ...["Inspector", "Evidence", "Impact"].map((t) =>
      btn(
        t,
        () => {
          tab = t;
          inspect();
        },
        tab === t ? "active" : "",
      ),
    ),
  );
  const d = $("detail");
  d.replaceChildren();
  if (!info) {
    d.append(el("h3", "No matching nodes"));
    return;
  }
  const n = info,
    p = n.payload || {},
    records = n.evidence.items;
  const demo = data.demo?.[n.id] || data.demo?.[p.subject];
  const label = (key) => {
    const item = nodes.find((entry) => entry.id === key) ||
      n.obligations?.find((entry) => entry.id === key);
    return item ? name(item) : "Related item";
  };
  const title = { contract: "Rule", test: "Example", function: "Function" };
  const linked = (key, text, detail) => {
    const b = btn("", () => select(key), "row");
    b.append(el("span", text), el("small", detail || "Open"), el("em", "›"));
    d.append(b);
  };
  const heading = (text) => d.append(el("h3", text));
  const line = (text) => d.append(el("p", text));
  const statusText = (e) =>
    ({
      proven: "Proven",
      passed: "Passed",
      failed: "Failed",
      disproven: "Disproven",
      unsupported: "Unsupported",
    })[e?.status] || "Unconfirmed";
  d.append(
    el("h2", n.name || "Unnamed " + n.kind),
    el("small", title[n.kind] || n.kind),
  );
  if (tab === "Evidence") {
    const proven = records.filter((e) => e.status === "proven").length;
    const passed = records.filter((e) => e.status === "passed").length;
    heading("What GraphC checked");
    if (!records.length)
      line(
        "No recorded checks for this item. Choose Verify to check the current graph.",
      );
    if (proven)
      line(
        proven +
          " " +
          (proven === 1 ? "rule holds" : "rules hold") +
          " under the stated assumptions.",
      );
    if (passed)
      line(
        passed +
          " " +
          (passed === 1 ? "example matched" : "examples matched") +
          " the expected result.",
      );
    for (const e of records) {
      const isSelf = e.obligation === n.id;
      linked(
        isSelf ? e.subject : e.obligation,
        isSelf ? "View " + label(e.subject) : label(e.obligation),
        statusText(e),
      );
      if (e.status === "failed" || e.status === "disproven")
        line("GraphC found an input that violates this check.");
      else if (!["proven", "passed"].includes(e.status))
        line("This check did not establish the expected behavior.");
    }
    if (n.evidence.total > records.length)
      line(
        "Showing " + records.length + " of " + n.evidence.total + " checks.",
      );
    if (records.some((e) => ["failed", "disproven"].includes(e.status)))
      d.append(btn("See failing inputs", () => report("counterexamples")));
    if (n.budgets?.checks?.length) {
      heading("Engineering budgets");
      for (const check of n.budgets.checks) {
        line((check.mode === "required" ? "Required" : "Advisory") + " · " +
          ({pending: "Awaiting measurement", unknown: "Evidence unavailable",
            passed: "Passed", failed: "Failed", stale: "Stale"})[check.status]);
        if (check.reason || check.diagnostic?.message)
          line(check.reason || check.diagnostic.message);
        const metrics = {
          peak_arena_bytes: "Peak arena memory", arena_allocations: "Arena allocations",
          latency_ns: "Latency", throughput_bytes_per_s: "Throughput",
          deterministic: "Determinism", effects: "Effects",
        };
        for (const [key, limit] of Object.entries(check.limits || {}))
          line((metrics[key] || key.replaceAll("_", " ")) + " · " + readable(limit));
        for (const [key, metric] of Object.entries(check.metrics || {})) {
          const label = metrics[key] || key.replaceAll("_", " ");
          const value = metric.value;
          const threshold = metric.threshold;
          const detail = value == null || threshold == null
            ? statusText(metric)
            : value + " " + metric.unit + " · limit " + threshold + " · " + statusText(metric);
          line(label + " · " + detail);
          if (metric.violations?.length) line(metric.violations.join(", "));
        }
      }
      d.append(btn("Check budgets", async () => {
        const measured = await rpc("measure_budgets", {id: n.id});
        if (info?.id === n.id && measured.snapshot === n.budgets.snapshot) {
          info.budgets = measured;
          inspect();
        }
      }));
    }
    if (n.kind === "function" && !p.effects?.length &&
        nodes.some((node) => node.kind === "function" && node.id !== n.id))
      d.append(btn("Compare performance", () => comparePerformance(n)));
    return;
  }
  if (tab === "Impact") {
    heading("What could change?");
    if (!n.impact.total)
      line("Nothing else in this graph depends on this item.");
    else
      line(
        n.impact.total +
          " " +
          (n.impact.total === 1 ? "item may" : "items may") +
          " need checking after a change.",
      );
    for (const k of n.impact.items)
      linked(
        k.id,
        k.name || title[k.kind] || k.kind,
        k.depth === 1 ? "Direct" : "Indirect",
      );
    if (n.impact.total > n.impact.items.length)
      line("Showing the first " + n.impact.items.length + " items.");
    return;
  }
  const owner = n.owner || n.metadata?.owner;
  if (typeof owner === "string") line("Assigned to " + owner);
  if (p.subject) linked(p.subject, label(p.subject), "Checks");
  if (p.contract) {
    heading("When");
    line(
      p.contract.requires === true
        ? "For every input"
        : condition(p.contract.requires, demo ? "Failure count" : "Input"),
    );
    heading("Expected behavior");
    const post = p.contract.ensures;
    if (
      Array.isArray(post) &&
      post[0] === "eq" &&
      post[1]?.[0] === "result" &&
      !Array.isArray(post[2])
    )
      line(outcome(post[2], demo));
    else line(condition(post, "Input"));
    if (p.contract.assumptions?.length) {
      heading("Depends on");
      for (const id of p.contract.assumptions) linked(id, label(id), "Rule");
    }
  } else if (n.kind === "test") {
    heading("Example");
    line(
      (demo ? "Failures" : "Input") +
        " · " +
        (p.args || []).map(readable).join(", "),
    );
    if (p.input !== undefined) line("Input buffer · " + bufferText(p.input));
    line("Expected · " + outcome(p.expected, demo));
    if (p.expected_output !== undefined)
      line("Expected output · " + bufferText(p.expected_output));
  }
  if (p.subject && records.length)
    line("Last check · " + statusText(records[0]));
  const params = p.interface?.params;
  if (Array.isArray(params)) {
    heading("What it does");
    if (demo === "retry")
      line("Decides how long to wait before trying the connection again.");
    else if (demo === "count")
      line("Treats counts below one as the first failure.");
    else if (demo === "delay")
      line("Chooses a wait time from the failure count.");
    else
      line(
        "Takes " +
          (params.length ? params.map(typeLabel).join(", ") : "no inputs") +
          " and returns " +
          typeLabel(p.interface.result) +
          ".",
      );
    if (p.effects?.includes("input")) line("Reads a byte buffer supplied with the call.");
    if (p.effects?.includes("output")) line("Appends to the output buffer.");
    if ("body" in p)
      d.append(
        btn("Show pseudocode", () => show("Pseudocode", el("pre", pseudocode(p.body, label)))),
      );
    if (demo === "retry" || demo === "delay") {
      const rows =
        demo === "retry"
          ? [
              ["1 or fewer", "5 seconds"],
              ["2", "15 seconds"],
              ["3", "1 minute"],
              ["4 or more", "Stop retrying"],
            ]
          : [
              ["1", "5 seconds"],
              ["2", "15 seconds"],
              ["Other counts", "1 minute"],
            ];
      heading("Expected wait");
      const table = el("dl");
      for (const [count, wait] of rows)
        table.append(el("dt", count), el("dd", wait));
      d.append(table);
    }
    heading("Try it");
    const inputs = params.map((type, i) => {
      const field = el("input"),
        caption = el(
          "label",
          demo
            ? "Consecutive failures"
            : "Input " + (i + 1) + " · " + typeLabel(type),
        );
      field.value = demo ? "3" : type === "bool" ? "true" : "";
      field.placeholder = typeLabel(type);
      caption.append(field);
      d.append(caption);
      return field;
    });
    const args = () =>
      "[" +
      inputs
        .map((field, i) => {
          const v = field.value.trim();
          if (params[i] === "string") return JSON.stringify(field.value);
          if (
            !/^(?:true|false|-?(?:0|[1-9]\d*)(?:\.\d+)?(?:[eE][+-]?\d+)?)$/.test(
              v,
            )
          )
            throw Error("Enter a number or true or false for each input.");
          return v;
        })
        .join(",") +
      "]";
    let inputBuffer;
    if (p.effects?.includes("input")) {
      inputBuffer = el("input");
      const caption = el("label", "Input buffer");
      caption.append(inputBuffer);
      d.append(caption);
    }
    const actions = [btn("▷ Run", () => run(args(), "execute", inputBuffer?.value), "primary")];
    if (!p.effects?.length) actions.push(btn("Profile", () => run(args(), "profile")));
    d.append(group(...actions));
  }
  if (n.obligations?.length) {
    heading("Rules and examples");
    for (const k of n.obligations)
      linked(
        k.id,
        k.name || title[k.kind] || k.kind,
        statusText(records.find((e) => e.obligation === k.id)),
      );
  }
  if (!p.subject && !params && !n.obligations?.length)
    line("Select Impact to see which items depend on this " + n.kind + ".");
}
function typeLabel(t) {
  if (typeof t !== "string") return "a structured value";
  if (/^[iu]\d+$/.test(t)) return "a whole number";
  return (
    {
      bool: "true or false",
      f32: "a decimal number",
      f64: "a decimal number",
      string: "text",
    }[t] || t
  );
}
function readable(v) {
  if (v == null) return "No value";
  if (typeof v === "object") return "A structured value";
  return String(v);
}
function outcome(v, demo) {
  if (demo === "retry" && v === -1) return "Stop retrying";
  if ((demo === "retry" || demo === "delay") && typeof v === "number")
    return (
      (v === 60000 ? "1 minute" : v / 1000 + " seconds") + " (" + v + " ms)"
    );
  return readable(v);
}
function condition(expr, input) {
  if (!Array.isArray(expr)) return readable(expr);
  const [op, a, b, c] = expr;
  if (op === "arg") return input + (a ? " " + (a + 1) : "");
  if (op === "result") return "Result";
  const symbol = {
    eq: "=",
    le: "≤",
    lt: "<",
    ge: "≥",
    gt: ">",
    ne: "≠",
    and: "and",
    or: "or",
    add: "+",
    sub: "−",
    mul: "×",
    div: "÷",
  }[op];
  if (op === "if")
    return (
      "if " +
      condition(a, input) +
      ", then " +
      condition(b, input) +
      ", otherwise " +
      condition(c, input)
    );
  if (!symbol) return "A custom condition applies.";
  const term = (x) =>
    Array.isArray(x) && !["arg", "result"].includes(x[0])
      ? "(" + condition(x, input) + ")"
      : condition(x, input);
  return term(a) + " " + symbol + " " + term(b);
}
function setView(next) {
  if (next === "Expressions" && !info?.expressions)
    throw Error("Select a function to explore expressions.");
  view = next;
  tab = view === "Evidence" ? "Evidence" : "Inspector";
  inspect();
  draw(true);
}
function graph() {
  if (view === "Expressions" && info?.expressions) {
    const expr = info.expressions.items;
    return expr.map((e) => ({
      id: e.path,
      name: e.operation + " " + (e.value ?? e.index ?? ""),
      kind: "expression",
      label: e.type,
      statuses: [],
      detail: e,
      links: e.path ? [e.path.slice(0, e.path.lastIndexOf("/"))] : [],
    }));
  }
  let rows = nodes;
  if (view === "Architecture" && nodes.some((n) => n.kind === "function"))
    rows = nodes.filter(
      (n) => n.kind === "function" || n.id === selected || marks.includes(n.id),
    );
  if (view === "Changes" && change) {
    const byId = new Map(nodes.map((n) => [n.id, n]));
    for (const row of change.items)
      byId.set(row.id, {
        statuses: [],
        ...byId.get(row.id),
        ...row,
        label: row.changes.join(" · "),
      });
    rows = [...byId.values()];
  }
  return rows.map((n) => ({
    ...n,
    links: (n.dependencies || []).map((d) => d.target),
  }));
}
function draw(reset) {
  $("views").replaceChildren(
    ...views.map((v) => btn(v, () => setView(v), view === v ? "active" : "")),
  );
  const rows = graph(),
    byId = new Map(rows.map((n) => [n.id, n]));
  const root = $("world");
  root.replaceChildren();
  if (!rows.length) {
    root.style.transform = "translate(24px,60px)";
    root.append(el("small", "No nodes in this view"));
    return;
  }
  const visiting = new Set();
  function depth(n) {
    if (n.depth != null) return n.depth;
    if (visiting.has(n)) return 0;
    visiting.add(n);
    n.depth =
      1 +
      Math.max(
        -1,
        ...n.links
          .filter((id) => byId.has(id))
          .map((id) => depth(byId.get(id))),
      );
    visiting.delete(n);
    return n.depth;
  }
  const cols = [];
  for (const n of rows) (cols[depth(n)] ??= []).push(n);
  width = 244 * cols.length - 70;
  height = 100 * Math.max(...cols.map((c) => c.length)) - 30;
  cols.forEach((col, j) =>
    col.forEach((n, k) => {
      n.x = j * 244;
      n.y = (height + 30 - col.length * 100) / 2 + k * 100;
    }),
  );
  const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
  root.append(svg);
  for (const n of rows) {
    for (const id of n.links) {
      const a = byId.get(id);
      if (!a) continue;
      const edge = document.createElementNS(svg.namespaceURI, "path");
      const l = a.x + 174,
        r = n.x,
        t = a.y + 35,
        b = n.y + 35;
      const hot =
        [n.id, id].includes(selected) ||
        [n.id, id].every((k) => marks.includes(k));
      edge.setAttribute(
        "d",
        "M" +
          l +
          " " +
          t +
          " C" +
          (l + 44) +
          " " +
          t +
          " " +
          (r - 44) +
          " " +
          b +
          " " +
          r +
          " " +
          b +
          " m-7 -4 l7 4 -7 4",
      );
      edge.setAttribute("stroke", hot ? "#ae95ff" : "#665884");
      edge.setAttribute("stroke-width", hot ? 2 : 1.5);
      edge.setAttribute("fill", "none");
      svg.append(edge);
    }
    const node = btn(
      "",
      () =>
        n.detail
          ? show(
              "Expression",
              el("p", n.name + " · " + typeLabel(n.detail.type)),
            )
          : nodes.some((r) => r.id === n.id)
            ? select(n.id)
            : show("Change", raw(n)),
      "node" +
        (n.id === selected ? " active" : "") +
        (marks.includes(n.id) || n.changes ? " mark" : ""),
    );
    node.style.left = n.x + "px";
    node.style.top = n.y + "px";
    const label = n.label || (view === "Evidence" ? status(n) : n.kind);
    node.title = name(n) + " · " + label;
    if (!n.detail) node.append(dot(n));
    node.append(
      el("span", icon(n.kind) + "   " + name(n)),
      el("small", String(label).slice(0, 20)),
    );
    node.ondblclick = () => {
      if (n.kind === "function" && selected === n.id) setView("Expressions");
    };
    root.append(node);
  }
  if (reset) fit();
}
function transform() {
  $("world").style.transform =
    "translate(" + x + "px," + y + "px) scale(" + zoom + ")";
  $("fit").textContent = Math.round(zoom * 100) + "%";
}
function fit() {
  const c = $("canvas");
  zoom = Math.max(
    0.22,
    Math.min(
      1.12,
      (c.clientWidth - 48) / width,
      (c.clientHeight - 135) / height,
    ),
  );
  x = (c.clientWidth - width * zoom) / 2;
  y = (c.clientHeight - height * zoom) / 2 - 12;
  transform();
}
function scale(
  f,
  px = $("canvas").clientWidth / 2,
  py = $("canvas").clientHeight / 2,
) {
  if (
    view === "Architecture" &&
    zoom * f > 1.65 &&
    info?.expressions &&
    !busy
  ) {
    setView("Expressions");
    return;
  }
  if (view === "Expressions" && zoom * f < 0.32 && f < 1 && !busy) {
    setView("Architecture");
    return;
  }
  const z = Math.max(0.15, Math.min(2.5, zoom * f));
  x = px - ((px - x) * z) / zoom;
  y = py - ((py - y) * z) / zoom;
  zoom = z;
  transform();
}
const canvas = $("canvas");
canvas.onwheel = (e) => {
  e.preventDefault();
  const rect = canvas.getBoundingClientRect();
  scale(
    Math.exp(-e.deltaY * 0.002),
    e.clientX - rect.left,
    e.clientY - rect.top,
  );
};
canvas.onpointerdown = (e) => {
  if (!e.target.closest("button")) canvas.setPointerCapture(e.pointerId);
};
canvas.onpointermove = (e) => {
  if (canvas.hasPointerCapture(e.pointerId)) {
    x += e.movementX;
    y += e.movementY;
    transform();
  }
};
$("plus").onclick = () => scale(1.2);
$("minus").onclick = () => scale(1 / 1.2);
$("fit").onclick = fit;
window.onresize = fit;
async function report(op) {
  const r = await rpc(op);
  log(op, r);
  if (op === "counterexamples") {
    show(
      "Counterexamples",
      el("small", r.items.length + " of " + r.total),
      ...r.items.flatMap((row) => {
        const values = row.details || {};
        const contents = [
          el("p", "Input · " + (values.args || []).map(readable).join(", ")),
          el(
            "p",
            "Expected " +
              readable(values.expected) +
              " · Received " +
              readable(values.actual),
          ),
        ];
        if (row.replayArgs)
          contents.push(
            btn("Replay input", async () => {
              const result = await rpc("execute", {
                id: row.subject,
                args: row.replayArgs,
              });
              log("Replay", result);
              show("Replay", el("p", "Result · " + readable(result.result)));
            }),
          );
        return contents;
      }),
      fold("Full response", r),
    );
    return;
  }
  if (op === "verify") await load();
  const title =
    op === "verify"
      ? r.ok
        ? "Verification passed"
        : "Verification failed"
      : op;
  show(
    title,
    el("p", r.checked + " items checked · " + r.obligations + " requirements"),
    fold(
      "Advanced results",
      op === "verify"
        ? {
            checked: r.checked,
            obligations: r.obligations,
            diagnostics: r.diagnostics,
            results: r.results,
          }
        : r,
    ),
  );
}
async function run(args, op = "execute", input) {
  const r = await rpc(op, { args, input });
  const title = name(info) + " · " + (op === "execute" ? "Result" : "Profile");
  log(title, r);
  show(
    title,
    op === "execute"
      ? group(
          el("h2", outcome(r.result, data.demo?.[selected])),
          ...(r.output ? [el("p", "Output buffer · " + bufferText(r.output.data)),
                         el("small", r.output.bytes + " bytes")] : []),
        )
      : group(
          el("p", r.timed_calls + " timed calls"),
          ...r.profile.measurements.map((m) =>
            el(
              "p",
              m.samples_ns.length +
                " samples · " +
                r.profile.repetitions +
                " repetitions per sample",
            ),
          ),
          fold("Advanced measurements", r),
        ),
    btn("Replay", () => run(args, op, input)),
  );
}
function comparePerformance(baseline) {
  const selector = el("select");
  for (const candidate of nodes.filter((n) => n.kind === "function" && n.id !== baseline.id)) {
    const option = el("option", name(candidate));
    option.value = candidate.id;
    selector.append(option);
  }
  const input = el("input");
  input.value = data.demo?.[baseline.id] ? "[3]" : "[]";
  const variant = el("label", "Candidate");
  const values = el("label", "Arguments");
  values.append(input);
  variant.append(selector);
  show(
    "Compare performance",
    el("p", "Baseline · " + name(baseline)),
    variant,
    values,
    btn("Measure", async () => {
      const result = await rpc("compare", {id: baseline.id, candidate: selector.value,
                                           args: input.value});
      const candidate = nodes.find((n) => n.id === selector.value);
      show("Performance comparison",
        ...result.measurements.map((row, i) => el("p",
          (i === 0 ? name(baseline) + " · baseline" : name(candidate) + " · candidate") +
          " · median " + row.median_ns + " ns per sample · " + row.samples_ns.length + " samples",
        )),
        ...result.excluded.map((row) => el("p", row.reason === "equivalence"
          ? "Candidate excluded because GraphC could not prove equivalence."
          : "Candidate excluded · " + (row.message || row.reason))),
      );
    }, "primary"),
  );
}

async function action(op, p = {}) {
  const result = await rpc(op, p);
  log(op, result);
  if (op === "commit" && !result.ok) {
    show("Commit blocked",
      el("p", "The draft is still open. Inspect its evidence and resolve the failed checks."),
      btn("Open draft", review, "primary"),
    );
    return;
  }
  $("modal").close();
  await load(0);
  if (op === "preview" || op === "stage") {
    setView("Changes");
    review();
  } else {
    setView("Dependencies");
    note(
      op === "commit"
        ? "Committed revision " + result.committed
        : "Draft discarded",
    );
  }
}
function editor(value) {
  if (data.review || data.staged) return review();
  const field = el("textarea");
  field.value = value || '{"changes": []}';
  field.spellcheck = false;
  show(
    "Propose a batch",
    field,
    group(
      btn(
        "Preview changes",
        () => action("preview", { proposal: field.value }),
        "primary",
      ),
    ),
  );
}
function review() {
  const r = data.review || data.staged;
  if (!r)
    return show(
      "Review changes",
      el("p", "No changes are waiting for review."),
      btn("Advanced batch editor", () => editor(info?.edit)),
    );
  const controls = group(btn("Discard", () => action("discard")));
  if (data.review)
    controls.append(btn("Stage draft", () => action("stage"), "primary"));
  else
    controls.append(
      btn("Verify draft", () => report("verify")),
      btn("Commit…", () =>
        show(
          "Commit to main?",
          raw(r.impact),
          btn("Confirm commit", () => action("commit"), "primary"),
        ),
      ),
    );
  show(
    data.review ? "Preview · " + r.total + " changes" : "Staged draft",
    controls,
    el("small", r.items.length + " of " + r.total + " change rows"),
    ...r.items.map((n) =>
      el("pre", name(n) + "   ·   " + n.changes.join(", ")),
    ),
    raw(r.impact),
    fold(
      "Proposed operations",
      JSON.parse(r.proposal, (key, value, context) =>
        typeof value === "number" &&
        !Number.isSafeInteger(value) &&
        context?.source
          ? context.source
          : value,
      ),
    ),
    fold("Review digest and details", r),
  );
}
$("review").onclick = () => task(review);
$("verify").onclick = () => task(() => report("verify"));
$("policy").onclick = () =>
  show(
    "Required checks",
    el("p", "Policy · " + data.policy.policy),
    ...(data.policy.require || []).map((check) =>
      el(
        "p",
        {
          type_checked: "Check input and output types",
          effects_checked: "Check allowed side effects",
        }[check] || readable(check).replaceAll("_", " "),
      ),
    ),
    el("p", data.policy.total + " additional rules"),
    fold("Advanced policy details", data.policy),
  );
$("refresh").onclick = () => task(() => load());
$("find").onkeydown = (e) => {
  if (e.key === "Enter")
    task(() => {
      query = e.target.value.trim();
      return load(0);
    });
};
document.onkeydown = (e) => {
  if ((e.metaKey || e.ctrlKey) && e.key === "k") {
    e.preventDefault();
    $("prompt").focus();
  }
};
$("command").onsubmit = (e) => {
  e.preventDefault();
  task(async () => {
    const input = $("prompt"),
      s = input.value.trim();
    if (!s) return;
    if (s === "verify") await report("verify");
    else if (s.startsWith("run "))
      await run(
        s.slice(4).startsWith("[") ? s.slice(4) : "[" + s.slice(4) + "]",
      );
    else if (s === "review") review();
    else if (s === "impact") {
      tab = "Impact";
      inspect();
    } else if (s === "evidence") setView("Evidence");
    else if (s.startsWith("find ") || !data.agent) {
      query = s.replace(/^find /, "");
      $("find").value = query;
      await load(0);
    } else {
      if (data.staged || data.review)
        throw Error("Finish the current review first.");
      const r = await rpc("agent", { prompt: s });
      log("Agent proposal", r);
      show(
        "Agent proposal",
        el("p", "Review the proposed batch before staging."),
        btn("Advanced batch editor", () => editor(r.proposal)),
      );
    }
    input.value = "";
  });
};
const viewId = [...crypto.getRandomValues(new Uint8Array(16))]
  .map((byte) => byte.toString(16).padStart(2, "0"))
  .join("");
function state() {
  return {
    nodes: nodes.map(({ name, id, kind }) => ({ name, id, kind })),
    selected,
    view,
    tab,
    version: data.version,
    view_id: viewId,
    highlight: marks,
  };
}
let ack, error;
async function poll() {
  try {
    if (!data || busy) return;
    const cmd = await rpc("poll", { state: state(), ack, error });
    if (!cmd.seq || cmd.seq === ack || busy) return;
    busy = true;
    try {
      if ($("modal").open) throw Error("User has a dialog open");
      if (json(cmd.version) !== json(data.version))
        throw Error("Graph changed, refresh studio.state");
      if (cmd.id && !nodes.some((n) => n.id === cmd.id))
        throw Error("Node no longer loaded");
      if (cmd.id) await select(cmd.id);
      marks = cmd.highlight || [];
      setView(cmd.view || view);
      note(cmd.note ? "Agent · " + cmd.note : "");
      if (cmd.id && view !== "Expressions") {
        const node = $("world").querySelector(".active");
        if (node) {
          x = canvas.clientWidth / 2 - (node.offsetLeft + 87) * zoom;
          y = canvas.clientHeight / 2 - (node.offsetTop + 35) * zoom;
          transform();
        }
      }
      log("Agent view", cmd);
      error = null;
    } catch (e) {
      error = e.message;
    } finally {
      ack = cmd.seq;
      busy = false;
    }
  } catch {
    $("status").textContent = "Studio offline";
  } finally {
    setTimeout(poll, 500);
  }
}
task(async () => {
  await load();
  if (!data.agent)
    $("prompt").placeholder = "Find a node, run 3, verify, impact, review…";
});
poll();
