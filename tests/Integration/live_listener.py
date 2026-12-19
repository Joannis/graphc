"""An existing client spans promotion, migration and rollback on one durable listener."""

import argparse
import concurrent.futures
import contextlib
import json
import os
import select
import signal
import socket
import sqlite3
import time
import subprocess
import tempfile
from pathlib import Path

from checkpoint import reducers
from flow import create, trace
from live import edit, step, result
from service import Client
from specializations import a, b, stage


def frame(data):
    return json.dumps(data).encode() + b"\n"


class Operator:
    def __init__(self, process):
        self.process = process

    def read(self):
        assert select.select([self.process.stdout], [], [], 12)[0], "no operator response"
        line = self.process.stdout.readline()
        assert line, self.process.stderr.read()[:512]
        return json.loads(line)

    def send(self, body):
        self.process.stdin.write(frame(body))
        self.process.stdin.flush()
        return self.read()


@contextlib.contextmanager
def serve(cli, db, *options, initial=None):
    command = [cli, "live", db, "--listen", "127.0.0.1:0", *options]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, bufsize=0) as proc:
        op = Operator(proc)
        try:
            if initial is not None:
                proc.stdin.write(frame(initial))
            start = op.read()
            assert start["event"] == "listening" and start["format"] == "graphc.live-listener/1", start
            assert start["host"] == "127.0.0.1" and 0 < start["port"] < 65536
            yield op, start, (start["host"], start["port"])
        finally:
            if proc.poll() is None:
                proc.terminate()
            try:
                assert proc.wait(timeout=12) == 0, proc.stderr.read()[:512]
            except subprocess.TimeoutExpired:
                proc.kill()
                raise


@contextlib.contextmanager
def peer(address):
    with socket.create_connection(address, timeout=10) as sock:
        with sock.makefile("rb") as incoming:
            def send(body):
                sock.sendall(frame(body))
                return json.loads(incoming.readline())
            yield send, sock, incoming


def rollover(cli, db, journal, editor, ids):
    durable = ["--live-store", journal]
    args = [*durable, "--root", ids["sum"], "--check", ids["check"], "--checkpoint", "requests"]
    with serve(cli, db, *args, initial=1) as (op, start, address), peer(address) as (send, _, _):
        assert start["generation"] == 1
        # The operator's stream and remote data plane have disjoint schemas.
        for value in ({"reload": {}}, {"status": True}, {"event": 1, "pinned": True},
                      {"pause": True}, {"output": {}}, {"event": 1, "drain": True}):
            assert send(value) == {"ok": False, "error": "field"}
        assert send({"event": 1})["error"] == "checkpoint"
        first = {"event": 3, "request_id": "first"}
        assert send(first) == dict(ok=True, request_id="first", generation=1, sequence=1,
                                   action=4, replayed=False)
        assert send(dict(first, event=4))["error"] == "conflict"
        assert send({"event": -20, "request_id": "failed"})["error"] == "state_invariant"

        with peer(address) as (next_client, pending, pending_stream):
            pending.sendall(b'{"request_id":"fragment","event":')
            assert op.send({"pause": True})["listener"]["paused"]
            assert send({"event": 9, "request_id": "paused"})["error"] == "paused"
            edit(editor.call, ids["sum"], step(["add", b, ["mul", a, 2]]))
            proposal = op.send({"reload": {"preview": True}})
            assert proposal["status"] == "preview"
            reviewed = op.send({"reload": {"if_review": proposal["review"]}})
            assert reviewed["code"] == proposal["code"] and reviewed["state"] == 4
            assert not op.send({"pause": False})["listener"]["paused"]
            # The incomplete frame was not a dispatched transition.
            pending.sendall(b"3}\n")
            response = json.loads(pending_stream.readline())
            assert response["action"] == 10 and response["generation"] == 2
            assert send(first)["replayed"] and send(first)["generation"] == 1
            assert next_client({"event": 1, "request_id": "ok"})["action"] == 12
            failed = op.send({"reload": {"id": ids["second"], "migration": ids["fail"],
                                         "state_check": ids["check2"]}})
            assert "error" in failed
            assert op.send({"status": True})["code"] == reviewed["code"]
            assert send({"event": 2, "request_id": "post"})["action"] == 16

            # Explicitly restore earlier code on the current state.
            rolled = op.send({"reload": {"snapshot": start["commit"]}})
            assert rolled["code"] == start["code"] and rolled["generation"] == 3
            assert send({"event": 2, "request_id": "back"})["action"] == 18
            op.process.send_signal(signal.SIGHUP)
            signalled = op.read()
            assert signalled["generation"] == 4 and signalled["code"] == reviewed["code"]
            assert next_client({"event": 1, "request_id": "next"})["action"] == 20
            changed = op.send({"reload": {"id": ids["second"], "migration": ids["upgrade"],
                                          "state_check": ids["check2"]}})
            assert changed["state"] == {"x": 20, "n": 0} and changed["generation"] == 5
            assert send({"event": 2, "request_id": "advanced"})["action"] == 22

        def submit(index):
            with peer(address) as (send, _, _):
                return send({"event": 1, "request_id": "client-" + str(index)})

        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            replies = list(pool.map(submit, range(16)))
        assert sorted(row["action"] for row in replies) == list(range(23, 39))
        status = op.send({"status": True})
        assert status["state"] == {"x": 38, "n": 17}
        assert status["listener"]["replayed"] == 2
        assert status["listener"]["processed"] == status["sequence"] == 23
        drained = op.send({"drain": True})
        assert drained["event"] == "drained" and not drained["listener"]["active"]

    with serve(cli, db, *durable, "--resume", "requests") as (op, active, address):
        assert active["state"] == status["state"] and active["code"] == status["code"]
        with peer(address) as (send, _, _):
            assert send(first)["action"] == 4
            assert send({"event": 1, "request_id": "fresh"})["action"] == 39
        op.process.terminate()
        assert op.read()["event"] == "drained"


def frames_and_timeouts(cli, db, journal, editor, ids):
    text = "hello" * 2048
    emit = stage(editor.call, [
        create("long", ["i64", "i64"], result(),
               trace(text, step(["add", a, b], ["byte", 0])), effects=["input", "output"])
    ])["long"]
    with serve(cli, db, "--root", emit, "--live-store", journal, "--checkpoint", "send",
               "--state", "2") as (op, _, address), peer(address) as (send, sock, incoming):
        first = {"event": 2, "request_id": "capture", "input": "X"}
        response = send(first)
        assert response["action"] == ord("X")
        assert response["output"]["data"] == text[:4096]
        page = send(dict(first, offset=response["output"]["next"]))
        assert page["replayed"] and page["output"]["data"] == text[4096:]
        assert send(dict(first, offset=0, input="Y"))["error"] == "conflict"
        assert send(dict(first, offset=0, request_id="other"))["error"] == "output"
        assert op.send({"status": True})["sequence"] == 1
        # A parse error and a successful request can be pipelined without
        # losing the tail of the buffer or exposing internal diagnostics.
        sock.sendall(b'{"event":1,"event":2}\n' + frame(first))
        invalid, replay = (json.loads(incoming.readline()) for _ in range(2))
        assert set(invalid) == {"ok", "error"} and not invalid["ok"]
        assert replay == dict(response, replayed=True)
        sock.sendall(b"{" * 65537)
        try:
            assert incoming.read(1) == b""
        except ConnectionResetError:
            pass

    # Release the only slot on timeout. A truncated event cannot run on a
    # later peer, even if it is assigned the same descriptor.
    with serve(cli, db, "--root", ids["sum"], "--state", "0", "--clients", "1",
               "--io-ms", "350") as (op, _, address):
        with peer(address) as (_, sock, incoming):
            sock.sendall(b'{"event":400')
            assert incoming.read(1) == b""
        with peer(address) as (send, sock, incoming):
            assert send({"event": 1})["action"] == 2  # edited during rollover
            sock.sendall(frame({"event": 2}) + frame({"event": 3}))
            assert [json.loads(incoming.readline())["sequence"] for _ in range(2)] == [2, 3]
            sock.sendall(b'{"event":400')
            sock.shutdown(socket.SHUT_WR)
            assert incoming.read(1) == b""
        metrics = op.send({"status": True})
        assert metrics["listener"]["timeouts"] >= 1 and metrics["state"] == 12
        assert metrics["listener"]["processed"] == 3


def drain_in_flight(cli, db, journal, ids):
    # Hold the only journal writer after the graph has started. The I/O
    # loop must close admission while a completed invocation waits to publish.
    with serve(cli, db, "--root", ids["sum"], "--live-store", journal, "--checkpoint", "drain",
               "--state", "1", "--drain-ms", "5000") as (op, _, address), peer(address) as (_, sock, stream):
        with sqlite3.connect(journal) as writer:
            writer.execute("BEGIN IMMEDIATE")
            sock.sendall(frame({"event": 1, "request_id": "final"}))
            # The next control reply would have to wait for the journal writer.
            time.sleep(0.08)
            op.process.stdin.write(frame({"status": True}))
            assert not select.select([op.process.stdout], [], [], 0.1)[0]
            op.process.terminate()
            time.sleep(0.08)
            writer.rollback()
        response = json.loads(stream.readline())
        assert response["action"] == 3 and not response["replayed"]
        assert stream.read(1) == b""
        assert op.read()["event"] == "drained"


def control_errors(cli, db, ids):
    options = ["--root", ids["sum"], "--state", "1"]
    command = [cli, "live", db, *options, "--listen", "127.0.0.1:0"]
    directory = os.open(db.parent, os.O_RDONLY | os.O_DIRECTORY)
    try:
        # A partial control frame and a true read error must terminate the
        # listener. Only EOF at a frame boundary may detach the operator.
        for streams in (dict(input=b'{"status":true}'), dict(stdin=directory)):
            failed = subprocess.run(command, **streams, capture_output=True, timeout=12)
            assert failed.returncode == 1, failed
            assert json.loads(failed.stdout)["event"] == "listening", failed
            assert json.loads(failed.stderr)["error"] == "input", failed
    finally:
        os.close(directory)
    with serve(cli, db, *options) as (op, _, address):
        op.process.stdin.write(frame({"status": True}))
        op.process.stdin.close()
        assert op.read()["state"] == 1
        with peer(address) as (send, _, _):
            assert send({"event": 1})["action"] == 2
        op.process.terminate()
        assert op.read()["event"] == "drained"


def main(tools, root):
    db, journal = root / "graph.db", root / "state.db"
    cli = tools / "graphc"
    with Client(tools / "graph-mcp", db, "--allow-spec-changes") as editor:
        ids = reducers(editor.call)
        for args in (["--listen", "0.0.0.0:0"], ["--listen", "127.0.0.1:65536"],
                     ["--listen", "127.0.0.1:0", "--clients", "65"],
                     ["--io-ms", "60001"], ["--drain-ms", "12"]):
            bad = subprocess.run([cli, "live", db, "--root", ids["sum"], "--state", "1", *args],
                                 stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
            assert bad.returncode != 0 and json.loads(bad.stderr)["error"] == "usage"
        control_errors(cli, db, ids)
        rollover(cli, db, journal, editor, ids)
        frames_and_timeouts(cli, db, journal, editor, ids)
        drain_in_flight(cli, db, journal, ids)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    with tempfile.TemporaryDirectory() as work:
        main(parser.parse_args().bin.resolve(), Path(work))
