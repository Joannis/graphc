const el = id => document.getElementById(id);
const previewOrigin = "http://127.0.0.1:8788";
const spec = el("spec");
const message = el("message");
const microphone = el("microphone");
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));
let token, ready = false, talking = false, building = false, openingMic = false;
let recorder, recordingTimer, player, previewId;
let history = [];

try {
    const saved = JSON.parse(localStorage.getItem("graphc.voice") || "{}");
    history = Array.isArray(saved.history) ? saved.history : [];
    spec.value = typeof saved.spec === "string" ? saved.spec : "";
    if (typeof saved.speech === "boolean") el("speech").checked = saved.speech;
} catch {
    // The conversation can still run when browser storage is unavailable.
}
function save() {
    try {
        localStorage.setItem("graphc.voice", JSON.stringify({history: history.slice(-24),
                              spec: spec.value, speech: el("speech").checked}));
    } catch { /* Storage is optional. */ }
}
function controls() {
    const recording = recorder?.state === "recording";
    el("send").disabled = !ready || talking || building || openingMic || recording;
    microphone.disabled = !ready || talking || building || openingMic ||
        !navigator.mediaDevices?.getUserMedia || !window.MediaRecorder;
    el("build").disabled = !ready || talking || building || openingMic || recording || !spec.value.trim();
    el("reset").disabled = talking || openingMic || recording;
}
function status(id, text, error = false) {
    const node = el(id);
    node.textContent = text;
    node.classList.toggle("error", error);
}
function displayTurn(turn) {
    el("turns").querySelector(".welcome")?.remove();
    const row = document.createElement("p");
    row.className = "turn " + (turn.role === "user" ? "user" : "assistant");
    row.textContent = turn.text;
    el("turns").append(row);
    el("turns").scrollTop = el("turns").scrollHeight;
}
history.forEach(displayTurn);
function addTurn(role, text) {
    const turn = {role, text};
    history.push(turn);
    displayTurn(turn);
    save();
}
async function request(path, body) {
    const headers = {"X-Workbench": token};
    if (!(body instanceof Blob)) {
        headers["Content-Type"] = "application/json";
        body = JSON.stringify(body);
    }
    const reply = await fetch(path, {method: "POST", headers, body});
    if (reply.ok && path === "/api/speak") return reply.blob();
    const data = await reply.json();
    if (!reply.ok) throw new Error(data.error);
    return data;
}
function preview(latest) {
    if (!latest || latest.id === previewId) return;
    previewId = latest.id;
    const url = previewOrigin + "/" + previewId + "/";
    el("app-preview").src = url;
    el("app-preview").title = latest.title + " preview";
    el("app-preview").hidden = false;
    el("empty-preview").hidden = true;
    el("open-preview").href = url;
    el("open-preview").hidden = false;
}
async function refresh() {
    try {
        const {model, latest, token: nextToken} = await (await fetch("/api/status")).json();
        token = nextToken;
        ready = model === "ready";
        el("model").textContent = ready ? "GraphC Dory 2.0 ready" : model;
        el("model").dataset.ready = ready;
        preview(latest);
    } catch {
        ready = false;
        el("model").textContent = "Local service unavailable";
        el("model").dataset.ready = false;
    }
    controls();
}
function stopSpeech() {
    player?.pause();
    player = undefined;
}
async function speak(text) {
    if (!el("speech").checked) return;
    const blob = await request("/api/speak", {text});
    if (recorder?.state === "recording" || openingMic || talking) return;
    const url = URL.createObjectURL(blob);
    const audio = new Audio(url);
    const release = () => URL.revokeObjectURL(url);
    player = audio;
    audio.addEventListener("ended", release, {once: true});
    audio.addEventListener("pause", release, {once: true});
    try { await audio.play(); }
    catch (error) {
        release();
        status("chat-status", "The browser blocked audio playback. " + error.message, true);
    }
}
async function chat(text) {
    const previous = history.slice(-6);
    const requestedSpec = spec.value;
    status("chat-status", "Dory is drafting the spec…");
    const result = await request("/api/converse", {message: text, history: previous, spec: requestedSpec});
    addTurn("user", text);
    addTurn("assistant", result.reply);
    if (spec.value === requestedSpec) {
        spec.value = result.spec;
        save();
        status("chat-status", "");
    } else {
        status("chat-status", "Kept your edits to the spec.");
    }
    return result.reply;
}
async function converse(getText) {
    stopSpeech();
    talking = true;
    controls();
    let reply;
    try {
        reply = await chat(await getText());
    } catch (error) {
        status("chat-status", error.message, true);
    } finally {
        talking = false;
        controls();
    }
    if (reply) {
        try { await speak(reply); }
        catch (error) { status("chat-status", "Spoken reply unavailable. " + error.message, true); }
    }
}
el("conversation").addEventListener("submit", async event => {
    event.preventDefault();
    const text = message.value.trim();
    if (!text || talking || !ready || recorder?.state === "recording") return;
    message.value = "";
    await converse(() => text);
    if (el("chat-status").classList.contains("error") && history.at(-2)?.text !== text && !message.value) {
        message.value = text;
    }
});
microphone.addEventListener("click", async () => {
    if (recorder?.state === "recording") {
        recorder.stop();
        return;
    }
    stopSpeech();
    openingMic = true;
    controls();
    let stream;
    try {
        stream = await navigator.mediaDevices.getUserMedia({audio: {
            echoCancellation: true, noiseSuppression: true, autoGainControl: true,
        }});
        const chunks = [];
        const capture = new MediaRecorder(stream);
        recorder = capture;
        capture.ondataavailable = ({data}) => { if (data.size) chunks.push(data); };
        capture.onstop = async () => {
            clearTimeout(recordingTimer);
            stream.getTracks().forEach(track => track.stop());
            microphone.classList.remove("recording");
            microphone.querySelector("span").textContent = "Talk";
            recorder = undefined;
            await converse(async () => {
                status("chat-status", "Transcribing on this device…");
                const clip = new Blob(chunks, {type: capture.mimeType});
                const {text} = await request("/api/transcribe", clip);
                return text;
            });
        };
        capture.start(250);
        recordingTimer = setTimeout(() => {
            if (capture.state === "recording") capture.stop();
        }, 45000);
        microphone.classList.add("recording");
        microphone.querySelector("span").textContent = "Finish";
        status("chat-status", "Listening…");
    } catch (error) {
        stream?.getTracks().forEach(track => track.stop());
        status("chat-status", "Microphone unavailable. " + error.message, true);
    } finally {
        openingMic = false;
        controls();
    }
});
el("build").addEventListener("click", async () => {
    building = true;
    stopSpeech();
    controls();
    status("build-status", "Starting build…");
    try {
        const {job} = await request("/api/build", {spec: spec.value});
        while (true) {
            const response = await fetch("/api/build/" + job);
            const progress = await response.json();
            if (!response.ok) throw new Error(progress.error);
            status("build-status", progress.message, progress.state === "failed");
            if (progress.state === "ready") {
                preview(progress.preview);
                status("build-status", progress.preview.cases + " cases passed on native GraphC and WebAssembly.");
                break;
            }
            if (progress.state === "failed") break;
            await wait(900);
        }
    } catch (error) {
        status("build-status", error.message, true);
    } finally {
        building = false;
        controls();
    }
});
el("reset").addEventListener("click", () => {
    stopSpeech();
    spec.value = "";
    message.value = "";
    history = [];
    const welcome = document.createElement("p");
    welcome.className = "welcome";
    welcome.textContent = "What would you like to build?";
    el("turns").replaceChildren(welcome);
    status("chat-status", "");
    save();
    controls();
});
spec.addEventListener("input", () => { save(); controls(); });
el("speech").addEventListener("change", () => { if (!el("speech").checked) stopSpeech(); save(); });
await refresh();
setInterval(refresh, 4500);
