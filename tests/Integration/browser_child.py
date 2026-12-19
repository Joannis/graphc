"""Run a local browser application in an isolated profile, without a debug port."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import json
import os
import queue
import secrets
import shutil
import signal
import subprocess
import tempfile
import threading
import time


def chrome():
    path = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if path.exists():
        return str(path)
    return shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")


def stop_browser(process):
    # Terminating every child at once can interrupt Chrome's own shutdown.
    # The browser may finish before a helper closes its profile. Wait for
    # the dedicated session's entire process group before removing files.
    if process.poll() is None:
        process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait(timeout=5)
    # Probe first so normally exiting helpers have time to shut down.
    # Darwin can report EPERM while the last member is being reaped.
    # Retry a read-only probe in that window. A persistent failure still
    # fails the test, as does a group that outlives the final deadline.
    for action in (0, signal.SIGTERM, signal.SIGKILL):
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            try:
                os.killpg(process.pid, action)
            except ProcessLookupError:
                return
            except PermissionError:
                pass
            action = 0
            time.sleep(0.02)
    raise RuntimeError("browser helper did not exit")


def in_browser(directory, program, timeout=30, assets=None):
    """Run JS in a separate Chromium process. The script must return a JSON result."""
    endpoint = "/" + secrets.token_hex(16)
    results = queue.Queue()
    application = ("""<!doctype html><meta charset=utf-8><title>GraphC test</title><script>
    async function run() {
    """ + program + """
    }
    run().then(value => ({value})).catch(error => ({error:String(error), stack:error.stack}))
      .then(reply => fetch(location.href, {method:"POST",body:JSON.stringify(reply)}));
    </script>""").encode()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            if self.path == endpoint:
                mime, body = "text/html", application
            elif assets and self.path in assets:
                mime, body = assets[self.path]
            else:
                return self.send_error(404)
            self.send_response(200)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            size = int(self.headers.get("Content-Length", 0))
            if self.path != endpoint or not 0 < size <= 1024 * 1024:
                return self.send_error(400)
            results.put(json.loads(self.rfile.read(size)))
            self.send_response(204)
            self.end_headers()

    with tempfile.TemporaryDirectory(dir=directory, prefix="browser-") as profile, \
            ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True)
        url = f"http://127.0.0.1:{server.server_port}{endpoint}"
        command = [chrome(), "--headless=new", "--disable-background-networking", "--no-first-run",
                   "--no-default-browser-check", f"--user-data-dir={profile}", url]
        process = subprocess.Popen(command, start_new_session=True, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        thread.start()
        try:
            reply = results.get(timeout=timeout)
            assert "value" in reply, reply
            return reply["value"]
        finally:
            server.shutdown()
            thread.join(timeout=3)
            stop_browser(process)
