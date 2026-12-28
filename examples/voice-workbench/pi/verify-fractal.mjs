import assert from "node:assert/strict";
import {spawn} from "node:child_process";
import {once} from "node:events";
import {access, mkdtemp, readFile, rm} from "node:fs/promises";
import {tmpdir} from "node:os";
import {join} from "node:path";
import {setTimeout as delay} from "node:timers/promises";

export async function verifyFractal(preview, checkSignal) {
    const url = new URL(preview);
    assert.equal(url.origin, "http://127.0.0.1:8788");
    assert.match(url.pathname, /^\/[0-9a-f]{32}\/$/);
    const chrome = process.env.GRAPHC_GOAL_CHROME ||
        (process.platform === "darwin" ? "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" : "/usr/bin/chromium");
    await access(chrome);
    const dir = await mkdtemp(join(tmpdir(), "graphc-goal-browser-"));
    const browser = spawn(chrome, ["--headless=new", "--disable-background-networking", "--no-first-run",
        "--remote-debugging-port=0", "--user-data-dir=" + dir, "--window-size=1280,720", preview],
    {stdio: "ignore"});
    const finished = once(browser, "exit").catch(() => {});
    let ws;
    const poll = async (label, check, onMissing = () => "") => {
        for (let i = 0; i < 80; i++) {
            checkSignal?.throwIfAborted();
            const value = await check();
            if (value) return value;
            await delay(250);
        }
        throw new Error(label + ": " + await onMissing());
    };
    try {
        const ports = await poll("Chromium DevTools did not start", () =>
            readFile(join(dir, "DevToolsActivePort"), "utf8").catch(() => ""));
        const port = Number(ports.split("\n")[0]);
        const page = await poll("Preview tab did not load", async () =>
            (await (await fetch("http://127.0.0.1:" + port + "/json/list")).json())
                .find(tab => tab.type === "page" && tab.url === preview));
        ws = new WebSocket(page.webSocketDebuggerUrl);
        const connect = AbortSignal.timeout(5000);
        await once(ws, "open", {signal: checkSignal ? AbortSignal.any([connect, checkSignal]) : connect});
        let counter = 0;
        const waiters = new Map();
        ws.addEventListener("message", ({data}) => {
            const result = JSON.parse(data);
            const complete = waiters.get(result.id);
            if (complete) complete(result);
        });
        const evalPage = async expression => {
            checkSignal?.throwIfAborted();
            const id = ++counter;
            const result = await new Promise((resolve, reject) => {
                const timer = setTimeout(() => {
                    waiters.delete(id);
                    reject(new Error("Chromium acceptance check timed out."));
                }, 5000);
                waiters.set(id, response => {
                    clearTimeout(timer);
                    waiters.delete(id);
                    resolve(response);
                });
                ws.send(JSON.stringify({id, method: "Runtime.evaluate", params: {expression, returnByValue: true}}));
            });
            if (result.error || result.result?.exceptionDetails) throw new Error("Cannot inspect the preview page.");
            return result.result.result.value;
        };
        const frame = () => evalPage(`(() => {
            const c = document.querySelector("canvas");
            const status = document.getElementById("status");
            if (!c || !status || status.textContent) return null;
            const pixels = c.getContext("2d").getImageData(0, 0, c.width, c.height).data;
            const samples = [];
            for (let i = 0; i < pixels.length; i += 4 * 73)
                samples.push(pixels[i] << 16 | pixels[i+1] << 8 | pixels[i+2]);
            return {mode: document.getElementById("mode").textContent,
                    distinct: new Set(samples).size, samples: samples.join(",")};
        })()`);
        const diagnostic = () => evalPage('document.getElementById("status")?.textContent || document.body?.innerText');
        const first = await poll("The first fractal field did not render", async () => {
            const view = await frame();
            return (view?.mode === "Mandelbrot" || view?.mode === "Julia") && view.distinct > 12 && view;
        }, diagnostic);
        await evalPage(`document.querySelector('#play[aria-pressed="true"]')?.click()`);
        await poll("The fractal did not animate", async () => {
            const view = await frame();
            return view?.samples && view.samples !== first.samples;
        }, diagnostic);
        await evalPage(`document.querySelector('#play[aria-pressed="false"]')?.click()`);
        const paused = await frame();
        const next = first.mode === "Mandelbrot" ? "Julia" : "Mandelbrot";
        const key = next === "Julia" ? "ArrowRight" : "ArrowLeft";
        await evalPage(`dispatchEvent(new KeyboardEvent("keydown", {key:${JSON.stringify(key)}, bubbles:true}));`);
        await poll(key + " did not render " + next, async () => {
            const view = await frame();
            return view?.mode === next && view.distinct > 12 && view.samples !== paused.samples;
        }, diagnostic);
        return `Chromium rendered a colored ${first.mode} field, observed animation, and switched to ${next} with ${key}.`;
    } finally {
        ws?.close();
        if (browser.exitCode === null) browser.kill();
        await finished;
        await rm(dir, {recursive: true, force: true, maxRetries: 3});
    }
}
