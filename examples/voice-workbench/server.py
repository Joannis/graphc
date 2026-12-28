"""Device-local voice console and separate localhost origin for built apps."""

from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import logging
import os
from pathlib import Path
import re
import secrets
import signal
import socket
import subprocess
import sys
import tempfile
import threading
from urllib.parse import urlsplit
import uuid
import wave

from compiler import BuildError, HERE, PREVIEW_FILES, build, encoded, run
from prompts import SPEC, BUILD

HOST = "127.0.0.1"
CONSOLE = 8787
PREVIEW = 8788
ORIGIN = f"http://{HOST}:{CONSOLE}"
PREVIEW_ORIGIN = f"http://{HOST}:{PREVIEW}"
PORT_HOSTS = {CONSOLE: {f"{host}:{CONSOLE}" for host in (HOST, "localhost")},
              PREVIEW: {f"{host}:{PREVIEW}" for host in (HOST, "localhost")}}
CONTROL_ORIGINS = {f"http://{host}" for host in PORT_HOSTS[CONSOLE]}
ASSETS = {"index.html": "text/html; charset=utf-8", "console.css": "text/css; charset=utf-8",
          "console.js": "text/javascript; charset=utf-8"}
TEXT_LIMIT = 8000


class UnixHTTP(HTTPConnection):
    def __init__(self, path, timeout):
        super().__init__("localhost", timeout=timeout)
        self.path = str(path)

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self.path)


def inference_environment(executable):
    if sys.platform != "linux":
        return None
    libraries = str(Path(executable).parent)
    inherited = os.environ.get("LD_LIBRARY_PATH")
    return dict(os.environ, LD_LIBRARY_PATH=libraries + (":" + inherited if inherited else ""))


class LocalModels:
    def __init__(self, models):
        self.models = models
        self.process = None
        self.voice = None
        self.inference = threading.Lock()
        self.speech = threading.Lock()
        self.adapter_ready = False
        self.runtime = tempfile.TemporaryDirectory(prefix="voice-model-")
        self.socket = Path(self.runtime.name) / "dory.sock"

    def start(self):
        for name in ("base.gguf", "graphc-dory.gguf", "whisper.bin", "voice.onnx", "voice.onnx.json"):
            if not (self.models / name).is_file():
                raise RuntimeError(f"Missing bundled model {name}. Prepare the offline bundle.")
        executable = os.environ.get("DORY_SERVER", "/opt/dory/llama-server")
        self.process = subprocess.Popen(
            [executable,
             "--model", str(self.models / "base.gguf"),
             "--lora", str(self.models / "graphc-dory.gguf"),
             "--host", str(self.socket), "--alias", "graphc-dory-2",
             "--ctx-size", "12288", "--parallel", "1",
             "--n-gpu-layers", os.environ.get("DORY_GPU_LAYERS", "999"),
             "--batch-size", "256", "--ubatch-size", "128", "--no-ui", "--jinja",
             "--flash-attn", "on", "--reasoning", "off",
             "--override-kv", "dory2.num_loops=int:2,dory2.recurrent_kv_cache_mode=str:last_loop"],
            start_new_session=True, env=inference_environment(executable),
        )

    def close(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.runtime.cleanup()

    def request(self, route, payload=None, timeout=1):
        conn = UnixHTTP(self.socket, timeout)
        try:
            conn.request("GET" if payload is None else "POST", route,
                         body=None if payload is None else encoded(payload),
                         headers={"Content-Type": "application/json"})
            response = conn.getresponse()
            data = json.loads(response.read(256 * 1024))
            return response.status, data
        finally:
            conn.close()

    def readiness(self):
        if self.process.poll() is not None:
            return "Dory stopped. See the WendyOS app logs."
        try:
            status, _ = self.request("/health")
            if status == 200:
                if not self.adapter_ready:
                    adapter_status, adapters = self.request("/lora-adapters")
                    if adapter_status != 200 or not any(
                        Path(adapter["path"]).name == "graphc-dory.gguf" and adapter["scale"] == 1
                        for adapter in adapters
                    ):
                        return "GraphC Dory adapter did not load. See the app logs."
                    self.adapter_ready = True
                return "ready"
        except (OSError, ValueError, KeyError, TypeError):
            pass
        return "Loading GraphC Dory 2.0"

    def chat(self, prompt, context, limit):
        payload = {"model": "graphc-dory-2", "messages": [
            {"role": "system", "content": prompt},
            {"role": "user", "content": encoded(context).decode()},
        ], "max_tokens": limit, "temperature": 0.15,
            "response_format": {"type": "json_object"}}
        with self.inference:
            if self.readiness() != "ready":
                raise BuildError(self.readiness())
            try:
                status, result = self.request("/v1/chat/completions", payload, timeout=240)
                if status != 200:
                    raise BuildError(f"Dory inference failed ({status}): {str(result)[:350]}")
                choice = result["choices"][0]
                if choice.get("finish_reason") == "length":
                    raise BuildError("Dory reached its output limit. Try a smaller app or shorter spec.")
                return json.loads(choice["message"]["content"])
            except TimeoutError as exc:
                raise BuildError("Dory reached the local inference deadline.") from exc
            except (OSError, ValueError, KeyError, TypeError, IndexError) as exc:
                raise BuildError("Dory did not return a valid response.") from exc

    def transcribe(self, audio):
        with tempfile.TemporaryDirectory(prefix="voice-clip-") as tmp:
            directory = Path(tmp)
            if os.geteuid() == 0:
                os.chown(directory, 65534, 65534)
            src, wav, output = (directory / name for name in ("capture", "capture.wav", "reply"))
            src.write_bytes(audio)
            run(["ffmpeg", "-nostdin", "-v", "error", "-protocol_whitelist", "file,pipe",
                 "-i", str(src), "-t", "45", "-ac", "1", "-ar", "16000", "-c:a", "pcm_s16le", str(wav)],
                timeout=20, drop=True, cwd=directory)
            command = [os.environ.get("WHISPER_CLI", "/opt/whisper/whisper-cli"),
                       "-m", str(self.models / "whisper.bin"), "-f", str(wav), "-l", "auto",
                       "-t", "4", "-nt", "-otxt", "-of", str(output)]
            if os.environ.get("WHISPER_CPU") == "1":
                command.append("-ng")
            with self.inference:
                run(command, timeout=90, env=inference_environment(command[0]), cwd=directory)
            text = output.with_suffix(".txt").read_text().strip()
            if not text or re.fullmatch(r"[\[(].*[\])]", text):
                raise BuildError("No speech was detected. Try again or type a message.")
            return text[:2000]

    def speak(self, text):
        from piper_tts import PiperVoice

        with self.speech:
            if self.voice is None:
                self.voice = PiperVoice.load(self.models / "voice.onnx")
            audio = io.BytesIO()
            with wave.open(audio, "wb") as stream:
                self.voice.synthesize_wav(text, stream)
            return audio.getvalue()


def bounded_text(value, limit, label, required=True):
    if not isinstance(value, str) or len(value) > limit or (required and not value.strip()):
        raise BuildError(f"{label} must contain {'1–' if required else 'up to '}{limit} characters.")
    return value.strip()


class Workbench:
    def __init__(self, state, models):
        self.state, self.models = state.resolve(), models
        self.state.mkdir(mode=0o755, parents=True, exist_ok=True)
        (self.state / "previews").mkdir(mode=0o755, exist_ok=True)
        self.token = secrets.token_urlsafe(24)
        self.jobs = {}
        self.lock = threading.Lock()

    def latest(self):
        path = self.state / "latest.json"
        return json.loads(path.read_bytes()) if path.exists() else None

    def converse(self, data):
        if not isinstance(data, dict):
            raise BuildError("Expected a conversation message.")
        message = bounded_text(data.get("message"), 2000, "Message")
        spec = bounded_text(data.get("spec", ""), TEXT_LIMIT, "Spec", required=False)
        history = data.get("history", [])
        if not isinstance(history, list):
            raise BuildError("Expected a conversation history list.")
        turns = []
        for turn in history[-6:]:
            if not isinstance(turn, dict) or turn.get("role") not in ("user", "assistant"):
                raise BuildError("Conversation history entries need a user or assistant role.")
            turns.append({"role": turn["role"], "text": bounded_text(turn.get("text"), 2000, "Turn")})
        reply = self.models.chat(SPEC, {"message": message, "current_spec": spec, "history": turns}, 1800)
        if not isinstance(reply, dict):
            raise BuildError("Dory did not return a spec and reply.")
        return {"reply": bounded_text(reply.get("reply"), 1000, "Reply"),
                "spec": bounded_text(reply.get("spec"), TEXT_LIMIT, "Spec", required=False)}

    def start(self, spec):
        with self.lock:
            if any(job["state"] == "building" for job in self.jobs.values()):
                raise BuildError("A build is already running.")
            job = uuid.uuid4().hex
            self.jobs = {k: v for k, v in list(self.jobs.items())[-7:]}
            self.jobs[job] = {"state": "building", "message": "Sending approved spec to Dory"}
        threading.Thread(target=self.worker, args=(job, spec), daemon=True).start()
        return job

    def worker(self, job, spec):
        def set_job(state, message, **extra):
            with self.lock:
                self.jobs[job] = dict(extra, state=state, message=message)

        context = {"approved_spec": spec}
        for attempt in range(3):
            proposal = None
            try:
                proposal = self.models.chat(BUILD, context, 4700)
                metadata = build(proposal, self.state, job, lambda step: set_job("building", step),
                                 approved_spec=spec)
                set_job("ready", "Published to localhost", preview=metadata)
                return
            except BuildError as exc:
                if attempt < 2:
                    set_job("building", f"Repairing build after check {attempt + 1}")
                    context = {"approved_spec": spec, "failed_check": str(exc)[:2300]}
                    if proposal is not None:
                        context["previous_candidate"] = proposal
                        if len(encoded(context)) > 20000:
                            context.pop("previous_candidate")
                    continue
                set_job("failed", str(exc))
            except (OSError, ValueError, RuntimeError) as exc:
                logging.exception("Build failed")
                set_job("failed", f"Build failed: {exc}")
                return


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        logging.info(fmt, *args)

    @property
    def preview(self):
        return self.server.server_port == PREVIEW

    def reply(self, body, content_type, status=200):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        if self.preview:
            self.send_header("Content-Security-Policy",
                             "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; "
                             "worker-src 'self'; connect-src 'self'; style-src 'self' 'unsafe-inline'; "
                             "img-src data: 'self'; form-action 'none'; base-uri 'none'; "
                             f"frame-ancestors {' '.join(sorted(CONTROL_ORIGINS))}; sandbox allow-scripts allow-same-origin")
            self.send_header("Permissions-Policy", "camera=(), microphone=(), geolocation=(), usb=()")
        else:
            self.send_header("Content-Security-Policy",
                             "default-src 'self'; media-src blob:; object-src 'none'; base-uri 'none'; "
                             f"frame-src {PREVIEW_ORIGIN}; frame-ancestors 'none'")
        self.end_headers()
        self.wfile.write(body)

    def json(self, data, status=200):
        self.reply(encoded(data), "application/json", status)

    def local(self):
        if self.headers.get("Host") not in PORT_HOSTS[self.server.server_port]:
            self.json({"error": "Use the localhost URL."}, 403)
            return False
        return True

    def do_GET(self):
        if not self.local():
            return
        path = urlsplit(self.path).path
        if self.preview:
            if path == "/":
                latest = self.server.app.latest()
                if latest:
                    path = f"/{latest['id']}/"
            match = re.fullmatch(r"/([0-9a-f]{32})/([a-z.-]+)?", path)
            if match:
                name = match[2] or "index.html"
                if name in PREVIEW_FILES:
                    asset = self.server.app.state / "previews" / match[1] / name
                    if asset.is_file():
                        self.reply(asset.read_bytes(), PREVIEW_FILES[name])
                        return
        else:
            app = self.server.app
            if path == "/api/status":
                latest = app.latest()
                self.json({"model": app.models.readiness(), "latest": latest, "token": app.token})
                return
            if path == "/healthz":
                status = app.models.readiness()
                self.json({"model": status}, 200 if status == "ready" else 503)
                return
            if path.startswith("/api/build/"):
                with app.lock:
                    job = app.jobs.get(path.removeprefix("/api/build/"))
                if job:
                    self.json(job)
                    return
            name = path.removeprefix("/") or "index.html"
            if name in ASSETS:
                self.reply((HERE / "web" / name).read_bytes(), ASSETS[name])
                return
        self.json({"error": "Page not found."}, 404)

    def do_POST(self):
        if not self.local():
            return
        app = self.server.app
        if (self.preview or self.headers.get("Origin") not in CONTROL_ORIGINS
                or not secrets.compare_digest(self.headers.get("X-Workbench", ""), app.token)):
            self.json({"error": "Request must come from the workbench."}, 403)
            return
        path = urlsplit(self.path).path
        try:
            size = int(self.headers.get("Content-Length", 0))
            if not 0 < size <= (8 * 1024 * 1024 if path == "/api/transcribe" else 128 * 1024):
                raise BuildError("Request is empty or too large.")
            data = self.rfile.read(size)
            if path == "/api/transcribe":
                self.json({"text": app.models.transcribe(data)})
            elif path == "/api/converse":
                self.json(app.converse(json.loads(data)))
            elif path == "/api/speak":
                text = bounded_text(json.loads(data)["text"], 1000, "Speech")
                self.reply(app.models.speak(text), "audio/wav")
            elif path == "/api/build":
                spec = bounded_text(json.loads(data)["spec"], TEXT_LIMIT, "Approved spec")
                self.json({"job": app.start(spec)}, 202)
            else:
                self.json({"error": "Page not found."}, 404)
        except (BuildError, ValueError, KeyError, TypeError) as exc:
            self.json({"error": str(exc)}, 400)
        except (OSError, RuntimeError, ImportError) as exc:
            logging.exception("Local request failed")
            self.json({"error": f"Local service failed: {exc}"}, 500)


def main():
    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(message)s")
    models = LocalModels(Path(os.environ.get("WORKBENCH_MODELS", "/opt/models")).resolve())
    app = Workbench(Path(os.environ.get("WORKBENCH_STATE", "/state")), models)

    def stop(signum, frame):
        raise SystemExit(0)

    signal.signal(signal.SIGTERM, stop)
    try:
        with ThreadingHTTPServer((HOST, CONSOLE), Handler) as console, \
             ThreadingHTTPServer((HOST, PREVIEW), Handler) as preview:
            console.app = preview.app = app
            models.start()
            threading.Thread(target=preview.serve_forever, daemon=True).start()
            logging.info("GraphC workbench %s, built apps %s", ORIGIN, PREVIEW_ORIGIN)
            console.serve_forever()
    finally:
        models.close()


if __name__ == "__main__":
    main()
