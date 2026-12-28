import type {ExtensionAPI} from "@earendil-works/pi-coding-agent";
import {fileURLToPath} from "node:url";
import {resolve} from "node:path";
import {readGoal, runGoal} from "./goal.mjs";

const file = fileURLToPath(new URL("../../../build/voice-workbench/pi-goal.json", import.meta.url));

export default function workbenchGoal(pi: ExtensionAPI) {
    let current: AbortController | undefined;
    pi.registerCommand("goal", {
        description: "Run an approved GraphC workbench goal through build and independent verification",
        handler: async (args, ctx) => {
            const text = args.trim();
            if (!text || text === "status") {
                const goal = await readGoal(file);
                ctx.ui.notify(goal ? `${goal.status}: ${goal.message}${goal.preview ? "\n" + goal.preview : ""}`
                    : "Start with /goal <approved spec>. Use /goal resume or /goal pause to control the run.", "info");
                return;
            }
            if (text === "pause") {
                current?.abort(new Error("Paused by operator. A submitted Jetson build can still finish."));
                return;
            }
            if (current) {
                ctx.ui.notify("A goal is already running. Use /goal status or /goal pause.", "warning");
                return;
            }
            const custom = /^--check\s+(?:"([^"]+)"|(\S+))\s+(.+)$/s.exec(text);
            if (text.startsWith("--check") && !custom) {
                ctx.ui.notify("Use /goal --check PATH <approved spec>.", "warning");
                return;
            }
            current = new AbortController();
            void runGoal({
                file, objective: text === "resume" ? undefined : (custom?.[3] || text),
                checker: custom ? resolve(ctx.cwd, custom[1] || custom[2]) : undefined,
                signal: current.signal,
                progress: goal => ctx.ui.setStatus("workbench-goal", `Goal · ${goal.status} · ${goal.message}`),
            }).then(goal => ctx.ui.notify(`${goal.message}${goal.preview ? "\n" + goal.preview : ""}`,
                goal.status === "complete" ? "info" : "warning"))
                .catch(error => ctx.ui.notify(error.message, "error"))
                .finally(() => { current = undefined; });
        },
    });
}
