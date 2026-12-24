#!/usr/bin/env python3
"""Exercise an already linked examples/web_server.py service on loopback."""

import argparse
import contextlib
import errno
import json
import os
import resource
import select
import signal
import socket
import subprocess
import time
from pathlib import Path


def exercise(binary, peers=1000, workers=4):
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
        started = time.monotonic()
        opened, sends, disconnected, failures = [], [], [], []
        summary = None
        clients = []
        def failure(stage, i, error=None, response_bytes=None):
            row = {"stage": stage, "client": i,
                   "at_s": round(time.monotonic() - started, 3)}
            if i < len(opened):
                row["opened_s"] = round(opened[i], 3)
            if i < len(sends):
                row["sent_s"] = round(sends[i], 3)
            if error is not None:
                row.update(error=type(error).__name__, errno=getattr(error, "errno", None))
            if response_bytes is not None:
                row["response_bytes"] = response_bytes
            failures.append(row)
        try:
            listening = json.loads(server.stdout.readline())
            assert listening["event"] == "listening", listening
            endpoint = listening["host"], listening["port"]
            started = time.monotonic()
            for i in range(peers):
                if i and i % 8 == 0:
                    time.sleep(0.008)
                try:
                    client = stack.enter_context(socket.create_connection(endpoint, timeout=60))
                except OSError as error:
                    failure("connect", i, error)
                    break
                clients.append(client)
                opened.append(time.monotonic() - started)
            # Keep all original workload and response assertions. Collect a
            # bounded error report even when one peer has already reset.
            for i, client in enumerate(clients):
                sends.append(time.monotonic() - started)
                try:
                    client.sendall(f"GET /echo?{i} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())
                except OSError as error:
                    failure("send", i, error)
                    continue
                try:
                    client.shutdown(socket.SHUT_WR)
                except OSError as error:
                    if error.errno == errno.ENOTCONN:
                        disconnected.append(i)
                    else:
                        failure("shutdown", i, error)
            read_deadline = time.monotonic() + 65
            for i, client in enumerate(clients):
                try:
                    client.settimeout(max(0.001, read_deadline - time.monotonic()))
                    with client.makefile("rb") as stream:
                        response = stream.read()
                except OSError as error:
                    failure("read", i, error)
                    continue
                headers, _, body = response.partition(b"\r\n\r\n")
                if not headers.startswith(b"HTTP/1.1 200 OK\r\n") or body != str(i).encode():
                    failure("response", i, response_bytes=len(response))
            if not select.select([server.stdout], [], [], 10)[0]:
                raise RuntimeError("No natural stop summary received")
            summary = json.loads(server.stdout.readline())
            if server.wait(timeout=10) or summary["event"] != "stopped":
                raise RuntimeError(f"Unexpected exit: {summary}")
            if failures:
                raise RuntimeError(f"Socket or response failures: {len(failures)}")
            if (
                summary["connections"] != peers
                or summary["peak_peers"] != peers
                or summary["timeouts"]
                or summary["overloads"]
            ):
                raise RuntimeError(f"Load did not complete as requested: {summary}")
            return {**summary, "responses": len(clients),
                    "seconds": round(time.monotonic() - started, 3)}
        finally:
            print(json.dumps({"service_diagnostic": {
                "opened": len(opened), "admission_seconds": round(opened[-1], 3) if opened else None,
                "first_send_seconds": round(sends[0], 3) if sends else None,
                "last_send_seconds": round(sends[-1], 3) if sends else None,
                "disconnected_count": len(disconnected), "disconnected_first": disconnected[:10],
                "failure_count": len(failures), "first_failures": failures[:10],
                "summary": summary, "elapsed_s": round(time.monotonic() - started, 3)}}), flush=True)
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
