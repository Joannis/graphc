process.chdir(__dirname);
const { JSDOM } = require("jsdom"),
  fs = require("fs"),
  assert = require("node:assert");
const dom = new JSDOM(fs.readFileSync("index.html", "utf8"), {
  runScripts: "outside-only",
  url: "http://127.0.0.1/#test",
});
const w = dom.window,
  d = w.document;
w.HTMLDialogElement.prototype.showModal = function () {
  this.open = true;
};
w.HTMLDialogElement.prototype.close = function () {
  this.open = false;
};
const child = require("child_process").spawn(
  "python3",
  [
    "-u",
    "-c",
    `
from studio import *
s=Studio("graph-mcp",":memory:")
s.demo()
for line in sys.stdin:
 p=json.loads(line)
 try: print(json.dumps(s.dispatch(p.pop("op"),p)))
 except Exception as e: print(json.dumps({"message":str(e)}))
s.close()`,
  ],
  { stdio: ["pipe", "pipe", "inherit"] },
);
const lines = require("readline")
  .createInterface({ input: child.stdout })
  [Symbol.asyncIterator]();
let sent = false,
  acked = false;
w.fetch = async (_, options) => {
  const req = JSON.parse(options.body);
  let result;
  if (req.op === "poll") {
    result = {};
    if (req.ack) {
      acked = true;
      assert(!req.error);
    }
    if (!sent) {
      sent = true;
      result = {
        seq: 1,
        version: req.version,
        id: req.state.selected,
        view: "Evidence",
        note: "Here",
        highlight: [req.state.selected],
      };
    }
  } else {
    child.stdin.write(options.body + "\n");
    result = JSON.parse((await lines.next()).value);
  }
  if (result.message) console.error(result.message);
  return { ok: !result.message, json: async () => result };
};
const wait = async (fn) => {
  for (let i = 0; i < 200; i++) {
    if (fn()) return;
    await new Promise((r) => setTimeout(r, 40));
  }
  throw Error(d.body.textContent.slice(0, 1600));
};
const $ = (q) => d.querySelector(q),
  button = (t) =>
    [...d.querySelectorAll("button")].find((e) => e.textContent === t);
(async () => {
  w.eval(fs.readFileSync("studio.js", "utf8"));
  await wait(() => acked);
  assert.equal($("#note").textContent, "Agent · Here");
  assert.equal(d.querySelectorAll(".node").length, 10);
  for (const node of [...d.querySelectorAll("#nodes button")].map(
    (b) => b.textContent,
  )) {
    const row = () =>
      [...d.querySelectorAll("#nodes button")].find(
        (b) => b.textContent === node,
      );
    row().click();
    await wait(() => $("#status").textContent.includes("Local"));
    for (const tab of ["Inspector", "Evidence", "Impact"]) {
      [...d.querySelectorAll("#tabs button")]
        .find((b) => b.textContent === tab)
        .click();
      await Promise.resolve();
      assert.equal($("#detail pre, #detail textarea, #detail details"), null);
      assert.doesNotMatch(
        $("#detail").textContent,
        /[{}\[\]]|Implementation|[a-f0-9]{8}-[a-f0-9]{4}/,
      );
    }
  }
  [...d.querySelectorAll("#nodes button")]
    .find((b) => b.textContent.includes("Retry delay"))
    .click();
  await wait(() => $("#status").textContent.includes("Local"));
  button("Inspector").click();
  await Promise.resolve();
  assert($("#detail").textContent.includes("Stop retrying"));
  assert.equal($("#detail input").value, "3");
  button("Expressions").click();
  await wait(() => $(".node").textContent.includes("if"));
  button("▷ Run").click();
  await wait(() => $("#modal").open);
  assert($("#sheet").textContent.includes("60000"));
  $("#close").click();
  $("#review").click();
  await Promise.resolve();
  button("Advanced batch editor").click();
  await Promise.resolve();
  const field = $("textarea");
  const edit = JSON.parse(field.value);
  edit.changes[0].args.body = 0;
  field.value = JSON.stringify(edit);
  button("Preview changes").click();
  await wait(() => button("Stage draft"));
  button("Stage draft").click();
  await wait(() => button("Verify draft"));
  button("Verify draft").click();
  await wait(() => $("#title").textContent === "Verification failed");
  $("#close").click();
  $("#review").click();
  await Promise.resolve();
  button("Discard").click();
  await wait(() => $("#note").textContent.includes("discarded"));
  console.log("PASS DOM and MCP roundtrip");
})()
  .catch((e) => {
    console.error(e);
    process.exitCode = 1;
  })
  .finally(() => {
    child.stdin.end();
    w.close();
  });
