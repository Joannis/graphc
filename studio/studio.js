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
    ...historyLog.map(([t, r]) => btn(t, () => show(t, raw(r)))),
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
  const n = info;
  d.append(
    el("h2", name(n)),
    el("small", n.kind + "   ·   " + n.revision.slice(0, 10)),
  );
  if (tab === "Evidence") {
    d.append(el("h3", n.evidence.total + " evidence records"));
    for (const e of n.evidence.items) {
      const target = nodes.find((k) => k.id === e.obligation);
      d.append(
        btn(
          (target ? name(target) : e.kind) + " · " + e.status,
          () => select(e.obligation),
          "row",
        ),
        fold("Evidence details", e),
      );
    }
    d.append(btn("Counterexamples", () => report("counterexamples")));
  } else if (tab === "Impact") {
    d.append(el("h3", n.impact.total + " transitive dependents"));
    for (const k of n.impact.items)
      d.append(btn(name(k), () => select(k.id), "row"));
    d.append(fold("Dependency report", n.impact));
  } else {
    const p = n.payload;
    if (Array.isArray(p?.interface?.params)) {
      d.append(
        el("h3", "Signature"),
        el(
          "pre",
          "(" +
            p.interface.params
              .map((v) => (typeof v === "string" ? v : json(v)))
              .join(", ") +
            ") → " +
            JSON.stringify(p.interface.result).replaceAll('"', ""),
        ),
      );
      const input = el("input");
      input.value = p.interface.params.length === 1 ? "[3]" : "[]";
      input.ariaLabel = "Arguments as JSON";
      d.append(
        group(
          input,
          btn("▷ Run", () => run(input.value), "primary"),
          btn("Profile", () => run(input.value, "profile")),
        ),
      );
    }
    if (n.obligations?.length) {
      d.append(el("h3", "Obligations   ·   " + n.obligations.length));
      for (const k of n.obligations) {
        const b = btn(name(k), () => select(k.id), "row");
        const found = nodes.find((v) => v.id === k.id);
        if (found) b.append(dot(found));
        d.append(b);
      }
    }
    if (p?.subject)
      d.append(group(btn("Open subject", () => select(p.subject))));
    d.append(
      el("h3", p?.body ? "Implementation" : "Definition"),
      raw(p?.body ?? p),
    );
    if (n.edit)
      d.append(
        group(
          btn("Edit body", () => editor(n.edit)),
          btn("Flow", () => report("information_flow")),
        ),
      );
    d.append(fold("Node details", n));
  }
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
          ? show("Typed expression", raw(n.detail))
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
        const contents = [raw(row.details)];
        if (row.replayArgs)
          contents.push(
            btn("Replay " + row.replayArgs, async () => {
              const result = await rpc("execute", {
                id: row.subject,
                args: row.replayArgs,
              });
              log("Replay", result);
              show("Replay", raw(row.details), raw(result));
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
    raw(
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
async function run(args, op = "execute") {
  const r = await rpc(op, { args });
  const title = name(info) + " " + args;
  log(title, r);
  show(
    title,
    raw(r),
    btn("Replay", () => run(args, op)),
  );
}
async function action(op, p = {}) {
  const result = await rpc(op, p);
  log(op, result);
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
  if (!r) return editor(info?.edit);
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
$("policy").onclick = () => show("Policy requirements", raw(data.policy));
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
    else if (s.startsWith("run ")) await run(s.slice(4));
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
      editor(r.proposal);
    }
    input.value = "";
  });
};
function state() {
  return {
    nodes: nodes.map(({ name, id, kind }) => ({ name, id, kind })),
    selected,
    view,
    tab,
    version: data.version,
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
    $("prompt").placeholder = "Find a node, run [3], verify, impact, review…";
});
poll();
