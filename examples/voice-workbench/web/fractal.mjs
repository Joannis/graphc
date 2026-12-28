const ITERATIONS = 72;
const canvas = document.querySelector("canvas");
const ctx = canvas.getContext("2d", {alpha: false});
const image = ctx.createImageData(canvas.width, canvas.height);
const palette = new Uint8Array((ITERATIONS + 1) * 3);
const modes = ["mandelbrot", "julia"];
const modeNames = {mandelbrot: "Mandelbrot", julia: "Julia"};
const el = id => document.getElementById(id);
let mode = initialFractal;
let zoom = 1;
let paused = matchMedia("(prefers-reduced-motion: reduce)").matches;
let phase = 0;
let last = performance.now();
let lastPaint = 0;
let needsPaint = true;
let field, worker, revision = 0;

function renderField() {
    worker?.terminate();
    const id = ++revision;
    el("mode").textContent = modeNames[mode];
    el("status").textContent = "Rendering fractal…";
    for (const name of modes) el(name).setAttribute("aria-pressed", name === mode);
    worker = new Worker(new URL("./fractal-field.mjs", import.meta.url), {type: "module"});
    worker.onmessage = ({data}) => {
        if (data.id !== revision) return;
        el("status").textContent = data.error || "";
        if (data.field) {
            field = data.field;
            needsPaint = true;
        }
    };
    worker.onerror = () => { el("status").textContent = "Fractal worker failed to load."; };
    worker.postMessage({id, mode, width: canvas.width, height: canvas.height, zoom});
}

function draw(now) {
    if (!paused) phase += Math.min(60, now - last) * .00048;
    last = now;
    if (field && (needsPaint || (!paused && now - lastPaint > 32))) {
        for (let i = 0; i < ITERATIONS; i++) {
            const angle = 2.8 + Math.log1p(i) * 2.3 + phase;
            const glow = .17 + .83 * (1 - Math.exp(-i / 9));
            palette[3 * i] = 14 + glow * (124 + 108 * Math.cos(angle));
            palette[3 * i + 1] = 12 + glow * (108 + 97 * Math.cos(angle - 1.65));
            palette[3 * i + 2] = 26 + glow * (133 + 92 * Math.cos(angle + 1.25));
        }
        palette.set([7, 11, 24], 3 * ITERATIONS);
        for (let i = 0; i < field.length; i++) {
            const p = 3 * field[i], pixel = 4 * i;
            image.data[pixel] = palette[p];
            image.data[pixel + 1] = palette[p + 1];
            image.data[pixel + 2] = palette[p + 2];
            image.data[pixel + 3] = 255;
        }
        ctx.putImageData(image, 0, 0);
        lastPaint = now;
        needsPaint = false;
    }
    requestAnimationFrame(draw);
}

function show(name) {
    if (name === mode) return;
    mode = name;
    zoom = 1;
    renderField();
}
function magnify(factor) {
    const next = Math.min(8, Math.max(1, zoom * factor));
    if (next === zoom) return;
    zoom = next;
    renderField();
}
function updatePlay() {
    el("play").textContent = paused ? "Play" : "Pause";
    el("play").setAttribute("aria-pressed", paused);
}
function toggle() {
    paused = !paused;
    updatePlay();
}
for (const name of modes) el(name).onclick = () => show(name);
el("zoom-in").onclick = () => magnify(1.35);
el("zoom-out").onclick = () => magnify(1 / 1.35);
el("play").onclick = toggle;
addEventListener("keydown", event => {
    const actions = {
        ArrowLeft: () => show("mandelbrot"), ArrowRight: () => show("julia"),
        ArrowUp: () => magnify(1.35), ArrowDown: () => magnify(1 / 1.35),
        " ": toggle, Enter: toggle,
    };
    if ((event.key === " " || event.key === "Enter") && event.target instanceof HTMLButtonElement) return;
    if (!actions[event.key] || event.repeat) return;
    event.preventDefault();
    actions[event.key]();
});
updatePlay();
renderField();
requestAnimationFrame(draw);
