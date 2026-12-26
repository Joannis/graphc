#!/usr/bin/env python3
"""Small newline-framed MCP client for offline throughput benchmarks."""

import argparse
import json
import os
from pathlib import Path
from queue import Empty, Queue
import selectors
import subprocess
import sys
from threading import Thread
import time

PROTOCOL = "2025-11-25"
MAX_FRAME = 16 * 1024 * 1024
CLIENT = {"name": "graphc-throughput", "version": "1"}


def frame(message):
    return (json.dumps(message, separators=(",", ":")) + "\n").encode("utf-8")


def request_message(identifier, method, params):
    return {"jsonrpc": "2.0", "id": identifier, "method": method, "params": params}


def response_message(identifier, result):
    return {"jsonrpc": "2.0", "id": identifier, "result": result}


class PipelinedClient:
    """Send and receive independently on a single local subprocess connection.

    One caller owns requests and waits. The reader continuously drains stdout so
    a response arriving before the caller finishes sending cannot block the peer.
    """

    def __init__(self, command, *, timeout=10):
        if timeout <= 0:
            raise ValueError("timeout must be positive")
        self.timeout = timeout
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        os.set_blocking(self.process.stdin.fileno(), False)
        self.request_bytes = 0
        self.response_bytes = 0
        self.request_count = 0
        self.response_count = 0
        self.sequence = 0
        self.pending = set()
        self.received = {}
        self.messages = Queue()
        self.closed = False
        self.read_thread = Thread(target=self._read, name="mcp-frame-reader", daemon=True)
        self.read_thread.start()
        try:
            initialization = self.rpc("initialize", {"protocolVersion": PROTOCOL,
                "capabilities": {}, "clientInfo": CLIENT})
            if initialization.get("protocolVersion") != PROTOCOL:
                raise RuntimeError("Unexpected negotiated MCP protocol")
            self.notify("notifications/initialized")
        except BaseException:
            self.close(check=False)
            raise

    def _read(self):
        try:
            with self.process.stdout as stream:
                while line := stream.readline(MAX_FRAME + 1):
                    if len(line) > MAX_FRAME or not line.endswith(b"\n"):
                        raise ValueError("Oversize or incomplete MCP response frame")
                    message = json.loads(line)
                    if not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
                        raise ValueError("Invalid MCP response envelope")
                    self.response_bytes += len(line)
                    if "id" in message:
                        self.response_count += 1
                        self.messages.put(message)
                    elif not isinstance(message.get("method"), str):
                        raise ValueError("MCP notification has no method")
            self.messages.put(EOFError("MCP peer closed its response stream"))
        except (OSError, ValueError) as error:
            self.messages.put(error)

    def _write(self, message):
        if self.closed:
            raise RuntimeError("MCP client is closed")
        data = frame(message)
        if len(data) > MAX_FRAME:
            raise ValueError("MCP request exceeds frame bound")
        remaining = memoryview(data)
        fd = self.process.stdin.fileno()
        deadline = time.monotonic() + self.timeout
        with selectors.DefaultSelector() as writable:
            writable.register(fd, selectors.EVENT_WRITE)
            while remaining:
                wait = deadline - time.monotonic()
                if wait <= 0 or not writable.select(wait):
                    raise TimeoutError("MCP request did not finish writing")
                try:
                    size = os.write(fd, remaining)
                except BlockingIOError:
                    continue
                if size <= 0:
                    raise BrokenPipeError("MCP request pipe closed")
                self.request_bytes += size
                remaining = remaining[size:]

    def notify(self, method, params=None):
        message = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            message["params"] = params
        self._write(message)

    def request(self, method, params):
        self.sequence += 1
        identifier = self.sequence
        self._write(request_message(identifier, method, params))
        self.request_count += 1
        self.pending.add(identifier)
        return identifier

    def wait(self, identifier, *, timeout=None):
        if identifier not in self.pending:
            raise ValueError(f"Unknown pending MCP request {identifier!r}")
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while identifier not in self.received:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"MCP reply {identifier} timed out")
            try:
                message = self.messages.get(timeout=remaining)
            except Empty as error:
                raise TimeoutError(f"MCP reply {identifier} timed out") from error
            if isinstance(message, Exception):
                raise message
            other = message["id"]
            if type(other) is not int or other not in self.pending or other in self.received:
                raise ValueError(f"Unmatched MCP response ID {other!r}")
            self.received[other] = message
        self.pending.remove(identifier)
        result = self.received.pop(identifier)
        if "error" in result:
            raise RuntimeError(f"MCP request {identifier} failed: {result['error']}")
        return result["result"]

    def rpc(self, method, params):
        return self.wait(self.request(method, params))

    def close(self, *, check=True):
        if self.closed:
            return
        self.closed = True
        self.process.stdin.close()
        try:
            status = self.process.wait(timeout=self.timeout)
        except subprocess.TimeoutExpired:
            self.process.terminate()
            try:
                status = self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                status = self.process.wait(timeout=1)
        self.read_thread.join(timeout=1)
        if check and (status or self.read_thread.is_alive()):
            raise RuntimeError(f"MCP peer did not shut down cleanly: {status}")

    def __enter__(self):
        return self

    def __exit__(self, exc_type, *_):
        self.close(check=exc_type is None)


def synthetic_peer():
    def read():
        line = sys.stdin.buffer.readline()
        return json.loads(line) if line else None

    def write(identifier, result):
        sys.stdout.buffer.write(frame(response_message(identifier, result)))
        sys.stdout.buffer.flush()

    initialization = read()
    assert initialization["method"] == "initialize"
    assert initialization["params"]["protocolVersion"] == PROTOCOL
    write(initialization["id"], {"protocolVersion": PROTOCOL})
    assert read() == {"jsonrpc": "2.0", "method": "notifications/initialized"}
    first = read()
    assert first["method"] == "fixture/hold"
    second = read()
    if second is None:
        return
    assert second["method"] == "fixture/release"
    write(second["id"], {"acknowledged": first["id"]})
    write(first["id"], {"released_by": second["id"]})
    assert read() is None


def self_test():
    command = [sys.executable, "-B", str(Path(__file__).resolve()), "--peer"]
    with PipelinedClient(command, timeout=3) as client:
        first = client.request("fixture/hold", {})
        second = client.request("fixture/release", {})
        assert client.wait(first) == {"released_by": second}
        assert client.wait(second) == {"acknowledged": first}
        expected_requests = [request_message(1, "initialize", {"protocolVersion": PROTOCOL,
            "capabilities": {}, "clientInfo": CLIENT}),
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            request_message(first, "fixture/hold", {}), request_message(second, "fixture/release", {})]
        expected_responses = [response_message(1, {"protocolVersion": PROTOCOL}),
            response_message(second, {"acknowledged": first}),
            response_message(first, {"released_by": second})]
        assert client.request_count == client.response_count == 3
        assert client.request_bytes == sum(map(len, map(frame, expected_requests)))
        assert client.response_bytes == sum(map(len, map(frame, expected_responses)))
    assert client.process.returncode == 0 and not client.read_thread.is_alive()
    with PipelinedClient(command, timeout=3) as client:
        unsatisfied = client.request("fixture/hold", {})
        try:
            client.wait(unsatisfied, timeout=0.1)
        except TimeoutError:
            assert client.request_count == 2 and client.response_count == 1
        else:
            raise AssertionError("The peer released the first request before receiving the second")
    assert client.process.returncode == 0 and not client.read_thread.is_alive()
    print("PASS: same-connection release gate, out-of-order replies, wire byte counts, clean shutdown and bounded missing-request failure")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--self-test", action="store_true")
    modes.add_argument("--peer", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    synthetic_peer() if args.peer else self_test()
