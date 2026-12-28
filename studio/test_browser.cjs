const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const { once } = require("node:events");
const { mkdir } = require("node:fs/promises");
const { join, resolve } = require("node:path");
const { createInterface } = require("node:readline");
const { chromium } = require("playwright");

async function studio(args, callback) {
  const child = spawn("python3", [join(__dirname, "studio.py"), "--no-browser", ...args],
    { stdio: ["ignore", "pipe", "inherit"] });
  try {
    const lines = createInterface({input: child.stdout});
    const [url] = await once(lines, "line");
    await callback(url);
  } finally {
    child.kill("SIGINT");
    await once(child, "exit");
  }
}

async function run(db, failedPolicy, output) {
  await mkdir(output, {recursive: true});
  const browser = await chromium.launch({
    ...(process.env.CHROME ? { executablePath: process.env.CHROME } : {}),
  });
  const page = await browser.newPage({viewport: {width: 1440, height: 900}});
  const findNode = (text) => page.locator("#nodes button").filter({hasText: text}).first();
  const button = (name) => page.getByRole("button", {name, exact: true});
  const shot = (name) => page.screenshot({path: join(output, name + ".png")});
  try {
    const launch = ["--db", db, "-O2", "--solver-ms", "60000", "--solver-rlimit", "30000000"];
    await studio([...launch, "--policy", "release"], async (url) => {
      await page.goto(url);
      await findNode("Threshold reached").click();
      await page.getByRole("heading", {name: "Threshold reached", exact: true}).waitFor();
      await findNode("main").focus();
      await page.keyboard.press("Enter");
      await page.getByRole("heading", {name: "main", exact: true}).waitFor();
      const input = page.getByLabel("Input buffer", {exact: true});
      await input.fill("GraphC");
      await button("▷ Run").click();
      await page.getByText("Output buffer · R3JhcGhD").waitFor();
      await shot("01-base64-output");
      await page.locator("#close").click();
      assert.equal(await page.locator("#detail pre").count(), 0);
      await button("Show pseudocode").click();
      await page.getByText(/^return require/).waitFor();
      await shot("06-pseudocode");
      await page.locator("#close").click();
      await button("Impact").click();
      await page.getByText(/items may need checking/).waitFor();
      await shot("02-change-impact");
    });
    await studio([...launch, "--policy-file", failedPolicy], async (url) => {
      await page.goto(url);
      await findNode("Threshold reached").click();
      await page.locator("#tabs").getByRole("button", {name: "Evidence"}).click();
      await button("Check budgets").click();
      await page.getByText("Required · Failed").waitFor();
      const budget = await page.locator("#detail").innerText();
      assert.match(budget, /Latency · .*ns\/case · limit 0 · Failed/);
      await shot("03-failed-budget");
      await button("Compare performance").click();
      await page.getByLabel("Candidate").selectOption({label: "Threshold equivalent"});
      await page.getByLabel("Arguments").fill("[7,7]");
      await button("Measure").click();
      await page.getByText(/Threshold equivalent · candidate · median/).waitFor();
      await shot("04-performance-comparison");
      await page.locator("#close").click();
    });
    await studio(["--demo"], async (url) => {
      await page.goto(url);
      await findNode("Retry delay").click();
      await page.locator("#review").click();
      await button("Advanced batch editor").click();
      const textarea = page.locator("textarea");
      const proposal = JSON.parse(await textarea.inputValue());
      proposal.changes[0].args.body = 0;
      await textarea.fill(JSON.stringify(proposal));
      await button("Preview changes").click();
      await button("Stage draft").click();
      await button("Verify draft").click();
      await page.locator("#title").getByText("Verification failed", {exact: true}).waitFor();
      await page.locator("#close").click();
      await page.locator("#tabs").getByRole("button", {name: "Evidence"}).click();
      await page.locator("#detail").getByRole("button", {name: /Retry limit.*Failed/i}).click();
      await page.getByRole("heading", {name: "Retry limit"}).waitFor();
      await shot("05-failing-check");
    });
  } catch (error) {
    await shot("browser-failure");
    throw new Error(error.message + "\nVisible status: " + await page.locator("#status").innerText() +
                    "\nDialog: " + await page.locator("#sheet").textContent());
  } finally {
    await browser.close();
  }
  console.log("PASS browser, keyboard, budget, comparison and failing-check navigation");
}

const [database, policy, output] = process.argv.slice(2);
if (!database || !policy || !output)
  throw new Error("Usage: node studio/test_browser.cjs DATABASE FAILED_POLICY OUTPUT_DIR");
run(resolve(database), resolve(policy), resolve(output)).catch((error) => {
  console.error(error.message);
  process.exitCode = 1;
});
