#!/usr/bin/env python3
"""Exercise an already linked examples/web_server.py service on loopback."""

import argparse
import contextlib
import errno
import json
import os
import resource
import signal
import socket
import subprocess
import time
from pathlib import Path


def exercise(binary, peers=1000, workers=4, *, admission_delay=0.008):
    # Raise only this test process's soft limit, inherited by the child.
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    needed = peers + workers + 32
    if soft != resource.RLIM_INFINITY and soft < needed:
        if hard != resource.RLIM_INFINITY and hard < needed:
            raise RuntimeError(f"Need a descriptor limit of at least {needed}")
        resource.setrlimit(resource.RLIMIT_NOFILE, (needed, hard))
    command = [
        binary,
        "--listen",
        "127.0.0.1:0",
        "--concurrency",
        str(peers),
        "--max-connections",
        str(peers),
        "--workers",
        str(workers),
        "--state-scope",
        "peer",
        "--connection-ms",
        "60000",
    ]
    with (
        subprocess.Popen(
            command,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            env={"PATH": "/usr/bin:/bin"},
            start_new_session=True,
        ) as server,
        contextlib.ExitStack() as stack,
    ):
        try:
            listening = json.loads(server.stdout.readline())
            assert listening["event"] == "listening", listening
            endpoint = listening["host"], listening["port"]
            started = time.monotonic()
            clients = []
            for i in range(peers):
                # Pace at the scheduler's 32-peer accept burst, below the
                # 64-entry backlog. Avoid unnecessary delays that consume
                # the application's five-second receive timeout.
                if i and i % 32 == 0:
                    time.sleep(admission_delay)
                client = stack.enter_context(socket.create_connection(endpoint, timeout=60))
                clients.append(client)
            # All connections are open before the first complete request. Each
            # application response must return to the client that sent its id.
            for i, client in enumerate(clients):
                client.sendall(f"GET /echo?{i} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())
                try:
                    client.shutdown(socket.SHUT_WR)
                except OSError as error:
                    # A fast response can close the peer before Darwin's
                    # half-close. Validate the response and server counters below.
                    if error.errno != errno.ENOTCONN:
                        raise
            for i, client in enumerate(clients):
                with client.makefile("rb") as stream:
                    response = stream.read()
                headers, _, body = response.partition(b"\r\n\r\n")
                if not headers.startswith(b"HTTP/1.1 200 OK\r\n") or body != str(i).encode():
                    raise RuntimeError(f"Client {i} received {response[:180]!r}")
            summary = json.loads(server.stdout.readline())
            if server.wait(timeout=10) or summary["event"] != "stopped":
                raise RuntimeError(f"Unexpected exit: {summary}")
            if (
                summary["connections"] != peers
                or summary["peak_peers"] != peers
                or summary["timeouts"]
                or summary["overloads"]
            ):
                raise RuntimeError(f"Load did not complete as requested: {summary}")
            return {
                **summary,
                "responses": len(clients),
                "seconds": round(time.monotonic() - started, 3),
            }
        finally:
            if server.poll() is None:
                os.killpg(server.pid, signal.SIGKILL)
                server.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--peers", type=int, default=1000)
    parser.add_argument("--workers", type=int, default=4)
    args = parser.parse_args()
    print(json.dumps(exercise(args.binary.resolve(), args.peers, args.workers)))


if __name__ == "__main__":
    main()
