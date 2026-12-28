"use strict";

const byId = (id) => document.getElementById(id);
let token = location.hash.slice(1);
if (token) {
  sessionStorage.setItem("promise-token", token);
  history.replaceState(null, "", location.pathname);
} else {
  token = sessionStorage.getItem("promise-token");
}

let state;
let draft;
let proof;
let proposal;
let awaitingSend;
let busy = false;
let dismissed = "";
let pollBusy = false;
const cloning = (value) => structuredClone(value);
const editable = ({claim, allow_when, assumptions, examples = []}) =>
  cloning({claim, allow_when, assumptions, examples});
const same = (left, right) => JSON.stringify(left) === JSON.stringify(right);

function node(tag, text, className) {
  const element = document.createElement(tag);
  if (text !== undefined) element.textContent = text;
  if (className) element.className = className;
  return element;
}

function button(text, event, style = "") {
  const control = node("button", text, style);
  control.type = "button";
  control.addEventListener("click", event);
  return control;
}

async function rpc(op, data = {}) {
  const response = await fetch("/rpc", {
    method: "POST",
    headers: {"Content-Type": "application/json", "X-Studio": token || ""},
    body: JSON.stringify({op, ...data}),
  });
  if (response.status === 403) throw new Error("Open Promises from GraphC Studio again to reconnect.");
  const result = await response.json();
  if (!response.ok) throw new Error(result.message || "Studio could not complete this action.");
  return result;
}

function error(message) {
  byId("error").textContent = message;
  byId("error").hidden = !message;
}

function progress(message) {
  byId("ai-status").textContent = message;
  byId("ai-status").hidden = !message;
}

function changed() {
  proof = null;
  error("");
  renderResult(null);
  refreshActions();
}

function refreshActions() {
  if (!state) return;
  const dirty = !same(draft, editable(state));
  byId("save-state").textContent = dirty ? "Unsaved changes" : "Saved";
  byId("check").disabled = busy;
  byId("find-conflicts").disabled = busy;
  byId("save").disabled = busy || !dirty;
  byId("ask").disabled = busy;
  byId("request").hidden = !state.fleet;
  byId("request").disabled = busy || proof?.status !== "disproven" || state.job?.status === "sending";
}

function conditions(row, prefix) {
  const fragment = document.createDocumentFragment();
  for (const {name, label} of state.inputs) {
    const container = node("label", undefined, "condition");
    container.append(node("span", label));
    const select = node("select");
    select.setAttribute("aria-label", prefix + ": " + label);
    for (const [value, text] of [["either", "Either answer"], ["yes", "Yes"], ["no", "No"]]) {
      const option = node("option", text);
      option.value = value;
      select.append(option);
    }
    select.value = Object.hasOwn(row, name) ? (row[name] ? "yes" : "no") : "either";
    select.addEventListener("change", () => {
      if (select.value === "either") delete row[name];
      else row[name] = select.value === "yes";
      changed();
    });
    container.append(select);
    fragment.append(container);
  }
  return fragment;
}

function rules() {
  byId("rules").replaceChildren(...draft.allow_when.map((row, index) => {
    const label = "Rule " + (index + 1);
    const group = node("div", undefined, "group");
    group.setAttribute("role", "group");
    group.setAttribute("aria-label", label);
    const heading = node("div", undefined, "group-head");
    heading.append(node("strong", label), button("Remove rule", () => {
      draft.allow_when.splice(index, 1);
      rules();
      byId("add-rule").focus();
      changed();
    }, "quiet remove"));
    group.append(heading, conditions(row, label));
    return group;
  }));
  if (!draft.allow_when.length) byId("rules").append(node("p", "Access is blocked in every situation.", "hint"));
  byId("add-rule").disabled = draft.allow_when.length >= 32;
}

function examples() {
  byId("examples").replaceChildren(...draft.examples.map((example, index) => {
    const label = "Example " + (index + 1);
    const group = node("details", undefined, "group example");
    group.setAttribute("aria-label", label);
    const summary = node("summary", example.name || label);
    const head = node("div", undefined, "group-head");
    const nameLabel = node("label");
    const name = node("input");
    name.type = "text";
    name.value = example.name;
    name.maxLength = 200;
    name.setAttribute("aria-label", label + " name");
    name.addEventListener("input", () => { example.name = name.value; summary.textContent = name.value || label; changed(); });
    nameLabel.append(name);
    head.append(nameLabel, button("Remove", () => {
      draft.examples.splice(index, 1);
      examples();
      byId("add-example").focus();
      changed();
    }, "quiet remove"));
    const outcome = node("label", "Expected outcome", "condition example-result");
    const select = node("select");
    select.setAttribute("aria-label", label + " expected outcome");
    for (const text of ["Block access", "Allow access"]) select.append(node("option", text));
    select.selectedIndex = Number(example.allow);
    select.addEventListener("change", () => { example.allow = select.selectedIndex === 1; changed(); });
    outcome.append(select);
    group.append(summary, head, outcome, conditions(example.when, label));
    return group;
  }));
  if (!draft.examples.length) byId("examples").append(node("p", "Add a situation with a clear expected outcome.", "hint"));
  byId("add-example").disabled = draft.examples.length >= 32;
}

const aiPrefix = "AI assumption: ";

function assumptions() {
  byId("assumptions").replaceChildren(...draft.assumptions.map((text, index) => {
    const ai = text.startsWith(aiPrefix);
    const row = node("div", undefined, "assumption");
    const area = node("textarea");
    area.rows = 2;
    area.value = ai ? text.slice(aiPrefix.length) : text;
    area.setAttribute("aria-label", "Assumption " + (index + 1));
    area.addEventListener("input", () => {
      draft.assumptions[index] = (ai ? aiPrefix : "") + area.value;
      changed();
    });
    row.append(node("small", ai ? "AI suggested · Needs evidence" : "Needs evidence"), area, button("Remove", () => {
      draft.assumptions.splice(index, 1);
      assumptions();
      byId("add-assumption").focus();
      changed();
    }, "quiet remove"));
    return row;
  }));
  if (!draft.assumptions.length) byId("assumptions").append(node("p", "No assumptions recorded.", "hint"));
}

function facts(values) {
  const list = node("dl", undefined, "facts");
  for (const {name, label} of state.inputs) {
    if (Object.hasOwn(values, name)) list.append(node("dt", label), node("dd", values[name] ? "Yes" : "No"));
  }
  return list;
}

function decision(value) {
  return value ? "Allow access" : "Block access";
}

function renderResult(result, target = byId("result")) {
  const sample = result?.example;
  const outcome = result?.status;
  target.replaceChildren();
  if (!outcome) {
    target.append(node("p", "Check the promise to see what the current code would do.", "hint"));
    return;
  }
  const copy = {
    proven: ["The code follows this promise", `GraphC checked all ${result.cases} possible combinations.`],
    disproven: ["The code disagrees with this promise", sample ?
      `The promise says “${decision(sample.expected)}.” The code says “${decision(sample.actual)}.”` :
      "The checker found a case where the code behaves differently."],
    contradiction: ["The promise contradicts itself", `${result.total} ${result.total === 1 ? "conflict" : "conflicts"} in the rules and examples. Review the situations below.`],
  }[outcome] || ["The check is inconclusive", "Studio could not establish whether the code follows this promise."];
  const headline = node("div", undefined, "result-state" + (outcome === "proven" ? "" : " problem"));
  headline.append(node("strong", copy[0]), node("p", copy[1]));
  target.append(headline);
  if (sample) target.append(facts(sample.inputs));
  for (const [index, conflict] of (result.conflicts || []).entries()) {
    const detail = node("details", undefined, "finding");
    detail.open = index === 0;
    detail.append(node("summary", conflict.examples.join(" ↔ ")),
      node("p", conflict.examples.length === 2 ? "These examples require opposite outcomes in the same situation." :
        `This example says “${decision(conflict.expected)}.” The rule says “${decision(conflict.rule)}.”`, "hint"),
      facts(conflict.inputs));
    target.append(detail);
  }
}

function showProposal(next) {
  if (!next || next.id === dismissed || next.id === proposal?.id) return;
  proposal = next;
  const target = byId("proposal");
  target.hidden = false;
  target.replaceChildren(node("strong", next.source + " suggestion"), node("p", next.summary));
  if (next.draft.claim !== draft.claim) target.append(node("p", next.draft.claim));
  if (!same(next.draft.allow_when, draft.allow_when)) {
    const list = node("ul");
    for (const row of next.draft.allow_when) {
      const text = state.inputs.filter(({name}) => Object.hasOwn(row, name)).map(({name, label}) =>
        label + " — " + (row[name] ? "Yes" : "No")).join("; ");
      list.append(node("li", text));
    }
    if (!next.draft.allow_when.length) list.append(node("li", "Block access in every situation."));
    target.append(list);
  }
  const newAssumptions = (next.draft.assumptions || []).filter((item) => !state.assumptions.includes(item));
  if (newAssumptions.length) {
    const list = node("ul");
    target.append(node("strong", "New AI assumptions to verify"));
    for (const text of newAssumptions) list.append(node("li", text.replace(/^AI assumption: /, "")));
    target.append(list);
  }
  const removedAssumptions = state.assumptions.filter((item) => !(next.draft.assumptions || state.assumptions).includes(item));
  for (const text of removedAssumptions) target.append(node("p", "Removed assumption: " + text.replace(/^AI assumption: /, "")));
  const addedExamples = (next.draft.examples || []).filter((entry) => !draft.examples.some((old) => same(entry, old)));
  if (addedExamples.length) {
    const list = node("ul");
    target.append(node("strong", "New or changed examples"));
    for (const entry of addedExamples) list.append(node("li", entry.name + " — " + decision(entry.allow)));
    target.append(list);
  }
  const removedExamples = draft.examples.filter((entry) =>
    !(next.draft.examples || draft.examples).some((remaining) => remaining.name === entry.name));
  for (const entry of removedExamples) target.append(node("p", "Removed example: " + entry.name));
  renderResult(next.check);
  const actions = node("div", undefined, "actions");
  actions.append(button("Review in form", () => {
    draft = editable({...draft, ...next.draft});
    renderForm();
    proof = next.check;
    renderResult(proof);
    closeProposal();
    refreshActions();
    byId("claim").focus();
  }), button("Dismiss", () => { closeProposal(); renderResult(proof); }, "quiet"));
  if (state.fleet && next.check.status === "disproven") {
    actions.append(button("Apply and request update", () => confirmSend(next.id), "primary"));
  }
  target.append(actions);
}

function closeProposal() {
  dismissed = proposal?.id || dismissed;
  proposal = null;
  byId("proposal").hidden = true;
}

function renderJob(job) {
  if (!job) return;
  const target = byId("job");
  byId("fleet").hidden = false;
  const key = [job.id, job.status, job.status_unavailable, state.version].join(":");
  if (target.dataset.status === key) return;
  target.dataset.status = key;
  const labels = {sending: "Sending to Fleet…", queued: "Queued with Fleet",
                  working: "Fleet is updating the code", reviewing: "Fleet is reviewing the change",
                  accepted: "Fleet accepted the change", failed: "Fleet could not complete the change",
                  blocked: "Fleet needs help to proceed", needs_input: "Fleet needs more information",
                  canceled: "Update canceled", superseded: "Update superseded",
                  satisfied: "The checked code already follows the promise", error: job.message};
  target.replaceChildren(node("strong", labels[job.status] || job.status));
  if (job.goal) target.append(node("p", "Request " + job.goal, "hint"));
  if (job.version !== state.version) target.append(node("p", "This request is for an earlier saved version.", "hint"));
  if (job.status_unavailable) target.append(node("p", "Latest Fleet status is unavailable. Studio will try again.", "hint"));
}

function renderForm() {
  byId("claim").value = draft.claim;
  rules();
  examples();
  assumptions();
}

async function run(action) {
  if (busy) return;
  busy = true;
  error("");
  refreshActions();
  try { await action(); }
  catch (failure) { error(failure.message); }
  finally { busy = false; refreshActions(); }
}

async function apply(requestUpdate = false, proposalId = null) {
  await run(async () => {
    const result = await rpc("apply", {version: state.version, draft, proposal: proposalId,
                                      request_update: requestUpdate});
    state = await rpc("load");
    draft = editable(state);
    proof = result.check || (proposalId ? proposal?.check : proof);
    closeProposal();
    renderForm();
    renderResult(proof);
    renderJob(state.job);
  });
}

function confirmSend(proposalId = null) {
  awaitingSend = proposalId;
  byId("send-dialog").showModal();
  byId("cancel-send").focus();
}

async function poll() {
  if (!state || busy || pollBusy || document.hidden) return;
  pollBusy = true;
  try {
    const latest = await rpc("load", {track: true});
    if (latest.version === state.version) {
      showProposal(latest.proposal);
      state.job = latest.job;
      renderJob(latest.job);
      refreshActions();
    }
  } catch {
    // Explicit editor actions surface connection failures.
  } finally { pollBusy = false; }
}

async function start() {
  state = await rpc("load");
  draft = editable(state);
  byId("title").textContent = state.id.replaceAll("-", " ").replace(/^./, c => c.toUpperCase());
  document.title = byId("title").textContent + " · GraphC Studio";
  byId("scope").textContent = state.scope;
  byId("owner").textContent = "Owner: " + state.owner;
  byId("workspace").hidden = false;
  byId("actions").hidden = false;
  if (!state.assistant) {
    byId("chat").hidden = true;
    progress("A connected assistant can send suggestions to this form.");
  }
  renderForm();
  renderJob(state.job);
  refreshActions();
  showProposal(state.proposal);
  setInterval(poll, 1800);
}

byId("claim").addEventListener("input", () => { draft.claim = byId("claim").value; changed(); });
byId("add-rule").addEventListener("click", () => {
  draft.allow_when.push({});
  rules();
  byId("rules").lastElementChild.querySelector("select").focus();
  changed();
});
byId("add-example").addEventListener("click", () => {
  draft.examples.push({name: "", when: {}, allow: false});
  examples();
  const added = byId("examples").lastElementChild;
  added.open = true;
  added.querySelector("input").focus();
  changed();
});
byId("add-assumption").addEventListener("click", () => {
  draft.assumptions.push("");
  assumptions();
  byId("assumptions").lastElementChild.querySelector("textarea").focus();
  changed();
});
function checkPromise(overview) {
  return run(async () => {
    byId("result").replaceChildren(node("p", "Checking this promise…"));
    if (overview || matchMedia("(max-width: 765px)").matches) {
      byId("result-title").focus();
    }
    try {
      proof = await rpc("check", {version: state.version, draft});
      renderResult(proof);
    } catch (failure) {
      renderResult(null);
      throw failure;
    }
  });
}
byId("check").addEventListener("click", () => checkPromise(false));
byId("find-conflicts").addEventListener("click", () => checkPromise(true));
byId("save").addEventListener("click", () => apply());
byId("request").addEventListener("click", () => confirmSend());
byId("cancel-send").addEventListener("click", () => byId("send-dialog").close());
byId("confirm-send").addEventListener("click", () => {
  byId("send-dialog").close();
  apply(true, awaitingSend);
});
byId("chat").addEventListener("submit", (event) => {
  event.preventDefault();
  const message = byId("message").value.trim();
  if (!message) return byId("message").focus();
  run(async () => {
    progress("The assistant is drafting a suggestion…");
    try {
      const result = await rpc("suggest", {version: state.version, draft: proposal?.draft || draft, message});
      progress(result.question || "");
      if (!result.question) {
        byId("message").value = "";
        showProposal(result);
      }
    } catch (failure) {
      progress("");
      throw failure;
    }
  });
});
start().catch((failure) => {
  byId("save-state").textContent = "Unavailable";
  error(failure.message);
});
