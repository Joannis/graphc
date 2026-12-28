"""Open the workbench on this computer through an authenticated WendyOS LAN connection."""

import argparse
import logging
import os
import select
import shutil
import socket
import socketserver
import subprocess
import sys
import threading
import tty

APP = "sh.wendy.graphc.voice-workbench"
PORTS = (8787, 8788)
HOST = "127.0.0.1"
READY = b"workbench relay ready\n"


def relay(port):
    """Run inside the workbench container. Only its two loopback ports are reachable."""
    if sys.stdin.isatty():
        tty.setraw(sys.stdin.fileno())
    with socket.create_connection((HOST, port), timeout=300) as endpoint:
        def upstream():
            try:
                while data := os.read(sys.stdin.fileno(), 65536):
                    endpoint.sendall(data)
                endpoint.shutdown(socket.SHUT_WR)
            except OSError:
                pass

        sys.stdout.buffer.write(READY)
        sys.stdout.buffer.flush()
        threading.Thread(target=upstream, daemon=True).start()
        while data := endpoint.recv(65536):
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        # Browsers can open speculative connections before sending a request.
        # Give those sockets no device session until they carry HTTP data.
        try:
            readable, _, _ = select.select([self.request], [], [], 5)
            if not readable or not self.request.recv(1, socket.MSG_PEEK):
                return
        except OSError:
            return
        if not self.server.slots.acquire(timeout=15):
            return
        try:
            self.forward()
        except (OSError, RuntimeError) as exc:
            logging.warning("Workbench relay on port %d: %s", self.server.port, exc)
        finally:
            self.server.slots.release()

    def forward(self):
        with subprocess.Popen([
            self.server.wendy, "--device", self.server.device, "device", "attach", APP, "--",
            "/opt/voice/bin/python", "-u", "/opt/workbench/forward.py", "--relay", str(self.server.port),
        ], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
            try:
                readable, _, _ = select.select([proc.stdout], [], [], 20)
                if not readable or proc.stdout.readline(len(READY) + 1) != READY:
                    raise RuntimeError("The WendyOS app did not open its loopback relay.")
                self.request.settimeout(300)

                def upstream():
                    try:
                        while data := self.request.recv(65536):
                            proc.stdin.write(data)
                            proc.stdin.flush()
                    except OSError:
                        pass
                    finally:
                        try:
                            proc.stdin.close()
                        except OSError:
                            pass

                pump = threading.Thread(target=upstream, daemon=True)
                pump.start()
                while data := proc.stdout.read1(65536):
                    self.request.sendall(data)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                try:
                    self.request.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass


class Forward(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, port, device, wendy):
        super().__init__((HOST, port), Handler)
        self.port, self.device, self.wendy = port, device, wendy
        self.slots = threading.BoundedSemaphore(12)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    destinations = parser.add_mutually_exclusive_group(required=True)
    destinations.add_argument("--device", help="WendyOS LAN device selector")
    destinations.add_argument("--relay", type=int, choices=PORTS, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.relay:
        relay(args.relay)
        return
    wendy = shutil.which("wendy")
    if wendy is None:
        parser.error("The Wendy CLI is missing from PATH.")
    with Forward(PORTS[0], args.device, wendy) as console, Forward(PORTS[1], args.device, wendy) as preview:
        threading.Thread(target=preview.serve_forever, daemon=True).start()
        print(f"Workbench http://{HOST}:{PORTS[0]} via {args.device}", flush=True)
        try:
            console.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
