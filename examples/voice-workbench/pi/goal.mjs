import {mkdir, open, readFile, rename, unlink, writeFile} from "node:fs/promises";
import {dirname} from "node:path";
import {pathToFileURL} from "node:url";
import {setTimeout as delay} from "node:timers/promises";
import {verifyFractal} from "./verify-fractal.mjs";

const consoleURL = "http://127.0.0.1:8787";
const previewURL = "http://127.0.0.1:8788";
const budget = 3;

async function request(path, signal, payload, token) {
    const response = await fetch(consoleURL + path, {
        signal: AbortSignal.any([signal, AbortSignal.timeout(20000)]),
        ...(payload && {method: "POST", headers: {
            "Content-Type": "application/json", Origin: consoleURL, "X-Workbench": token,
        }, body: JSON.stringify(payload)}),
    });
    let body;
    try {
        body = await response.json();
    } catch {
        throw new Error("The Jetson workbench did not return JSON.");
    }
    if (!response.ok) throw Object.assign(new Error(body.error || "Workbench request failed."), {status: response.status});
    return body;
}

export async function readGoal(file) {
    try {
        return JSON.parse(await readFile(file, "utf8"));
    } catch (error) {
        if (error.code === "ENOENT") return null;
        throw error;
    }
}

async function claim(file) {
    const lock = file + ".lock";
    await mkdir(dirname(file), {recursive: true, mode: 0o700});
    try {
        const owner = Number(await readFile(lock, "utf8"));
        if (!Number.isSafeInteger(owner) || owner <= 0) throw new Error("The goal is being claimed.");
        let running = true;
        try { process.kill(owner, 0); } catch (error) {
            if (error.code === "ESRCH") running = false;
            else throw error;
        }
        if (running) throw new Error("A Pi session is already running this goal.");
        await unlink(lock);
    } catch (error) {
        if (error.code !== "ENOENT") throw error;
    }
    const writer = await open(lock, "wx", 0o600);
    try { await writer.writeFile(String(process.pid)); }
    finally { await writer.close(); }
    return () => unlink(lock);
}

export async function runGoal({file, objective, checker, signal, progress = () => {}}) {
    const release = await claim(file);
    try {
        const previous = await readGoal(file);
        const goal = objective ? {format: "graphc.pi.goal/1", objective, checker, attempt: 0, history: []} : previous;
        if (goal?.format !== "graphc.pi.goal/1") throw new Error("Start a goal with /goal <approved spec>.");
        if (goal.status === "complete") return goal;
        const fractal = !goal.checker && /\b(fractal|mandelbrot|julia)\b/i.test(goal.objective);
        if (!fractal && !goal.checker)
            throw new Error("Provide an independent check with /goal --check PATH <approved spec>.");
        if (goal.objective.length > 6500) throw new Error("The approved spec must fit in 6500 characters.");
        const verify = fractal ? verifyFractal : (await import(pathToFileURL(goal.checker).href)).default;
        if (typeof verify !== "function") throw new Error("The checker must export a default function.");
        if (!objective && goal.status === "blocked" && goal.attempt >= budget) {
            goal.attempt = 0;
            goal.failure = "";
        }
        async function save(status, message) {
            Object.assign(goal, {status, message, updated: new Date().toISOString()});
            const temporary = file + "." + process.pid;
            await writeFile(temporary, JSON.stringify(goal, null, 2) + "\n", {mode: 0o600});
            await rename(temporary, file);
            progress(goal);
        }
        try {
            const last = goal.history.at(-1);
            if (!objective && !goal.job && last?.failure) {
                const status = await request("/api/status", signal);
                if (status.latest?.id === last.job) {
                    goal.job = last.job;
                    await save("verifying", "Rechecking the published app before starting another build.");
                }
            }
            for (; goal.attempt < budget || goal.job;) {
                signal.throwIfAborted();
                if (!goal.job) {
                    const status = await request("/api/status", signal);
                    if (status.model !== "ready") throw new Error(status.model);
                    const acceptance = fractal ? "\nTV acceptance: the GraphC fractal template renders a colored, "
                        + "animated field, and the Left and Right keys select Mandelbrot and Julia." : "";
                    const spec = goal.objective + acceptance
                        + (goal.failure ? "\nPrevious check to fix: " + goal.failure : "");
                    signal.throwIfAborted();
                    // Finish recording the job ID if the operator pauses during submission.
                    const started = await request("/api/build", AbortSignal.timeout(20000), {spec}, status.token);
                    goal.job = started.job;
                    goal.attempt++;
                    await save("building", "Jetson accepted the approved spec.");
                }
                try {
                    const stopAt = Date.now() + 16 * 60 * 1000;
                    let reply;
                    while (Date.now() < stopAt) {
                        try {
                            reply = await request("/api/build/" + goal.job, signal);
                        } catch (error) {
                            if (error.status !== 404) throw error;
                            const live = await request("/api/status", signal);
                            if (live.latest?.id !== goal.job) throw new Error("Jetson restarted before publishing this job.");
                            reply = {state: "ready", preview: live.latest};
                        }
                        if (reply.state !== "building") break;
                        if (reply.message !== goal.message) await save("building", reply.message);
                        await delay(1200, undefined, {signal});
                    }
                    if (reply?.state === "building") {
                        await save("blocked", "The Jetson build is still running. Resume to continue watching this job.");
                        return goal;
                    }
                    if (reply?.state !== "ready") throw new Error(reply?.message || "Jetson build failed.");
                    const item = reply.preview;
                    if (item.id !== goal.job || !/^[0-9a-f]{32}$/.test(item.id) || item.cases < (fractal ? 6 : 1))
                        throw new Error("The published artifact is missing its GraphC case evidence.");
                    const preview = previewURL + "/" + item.id + "/";
                    await save("verifying", "Running independent acceptance checks on the published app.");
                    const evidence = await verify(preview, signal);
                    if (typeof evidence !== "string" || !evidence.trim())
                        throw new Error("The checker must report a concrete observation.");
                    goal.history.push({job: goal.job, cases: item.cases, evidence});
                    delete goal.job;
                    goal.preview = preview;
                    await save("complete", evidence);
                    return goal;
                } catch (error) {
                    if (signal.aborted) throw error;
                    if (error instanceof TypeError || error.name === "TimeoutError") throw error;
                    goal.failure = error.message.slice(0, 1000);
                    goal.history.push({job: goal.job, failure: goal.failure});
                    delete goal.job;
                    await save("repairing", goal.failure);
                }
            }
            await save("blocked", "The acceptance checks still fail. " + goal.failure);
        } catch (error) {
            await save(signal.aborted ? "paused" : "blocked", error.message);
        }
        return goal;
    } finally {
        await release();
    }
}
