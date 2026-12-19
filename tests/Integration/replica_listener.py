"""Keep clients attached as independently administered replicas advance."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, ExitStack
from pathlib import Path
import subprocess
import tempfile

from deployment import Cluster
from flow import a, b, create
from live_listener import Operator, peer
from service import Client
from specializations import stage


@contextmanager
def serve(cluster, name, decision):
    cmd = [cluster.cli, "deploy", "serve", cluster.root / name, "--fleet", cluster.config,
           "--decision", decision, "--listen", "127.0.0.1:0", "--clients", "4", *cluster.flags]
    with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, bufsize=0) as proc:
        op = Operator(proc)
        try:
            start = op.read()
            assert start["format"] == "graphc.replica/1" and start["event"] == "listening"
            assert start["member"] == name and start["decision"] == decision
            assert not start["stats"]["query_executions"] and not start["stats"]["jit_links"]
            assert start["host"] == "127.0.0.1" and 0 < start["port"] < 65536
            with peer((start["host"], start["port"])) as (send, _, _):
                yield op, send
        finally:
            if proc.poll() is None:
                proc.terminate()
            try:
                assert proc.wait(timeout=12) == 0, proc.stderr.read()[:512]
            except subprocess.TimeoutExpired:
                proc.kill()
                raise


def exercise(tools, root):
    c = Cluster(tools, root)
    with Client(tools / "graph-mcp", c.db, "--allow-spec-changes") as session:
        function = create("update", ["i64", "i64"], "i64", ["add", a, b], effects=[])
        entry = stage(session.call, [function])["update"]

    def decide(package, expected, last):
        p = c.propose(package, expected, last)["proposal"]
        votes = [(name, c.prepare(name, p, name == "east")) for name in c.members]
        return c.commit(p, votes[:2])["decision"]

    first = c.bundle(entry)
    old = decide(first, 10, "none")
    base = ["deploy", "serve", root / "east", "--fleet", c.config, "--decision", old]
    c.command(*base, error="usage")
    c.command(*base, "--listen", "127.0.0.1:0", error="conflict")
    for name in c.members:
        c.activate(name, old)
    c.command(*base, "--listen", "0.0.0.0:0", error="usage")
    c.command(*base, "--listen", "127.0.0.1:0", "-O2", error="release_environment")
    c.command(*base, "--listen", "127.0.0.1:0", "--sign", c.keys["east"], error="usage")

    with ExitStack() as stack:
        ops, connections = {}, {}
        for name in c.members:
            ops[name], connections[name] = stack.enter_context(serve(c, name, old))

        def call(name, pin):
            return connections[name](dict(decision=pin, args=[18, 5]))

        def check(name, pin, epoch, expected):
            assert call(name, pin) == {"ok": True, "decision": pin, "member": name,
                                      "epoch": epoch, "result": expected}

        for invalid in [{"activate": old}, {"status": True}, {"pause": True}, {"event": 1},
                        {"args": [18, 5]}, {"args": [18, 5], "decision": old, "op": "commit"}]:
            assert connections["west"](invalid) == {"ok": False, "error": "field"}
        assert ops["west"].send({"activate": old})["error"] == "field"
        assert ops["west"].send({"pause": True})["listener"]["paused"]
        assert call("west", old) == {"ok": False, "error": "paused"}
        check("east", old, 1, 23)
        assert not ops["west"].send({"pause": False})["listener"]["paused"]
        with Client(tools / "graph-mcp", c.db) as agent:
            tx = agent.call("begin")["tx"]
            agent.call("mutate", id=entry, tx=tx, body=["sub", a, b])
            agent.call("commit", tx=tx)
        new = decide(c.bundle(entry), 4, old)
        # A committed decision has no effect on a site before activation.
        for name in c.members:
            check(name, old, 1, 23)
            assert call(name, new) == {"ok": False, "error": "conflict"}

        def race():
            for _ in range(12):
                for pin, epoch, expected in ((old, 1, 23), (new, 2, 13)):
                    answer = call("east", pin)
                    assert answer in (dict(ok=False, error="conflict"),
                                      dict(ok=True, member="east", decision=pin, epoch=epoch,
                                           result=expected)), answer

        with ThreadPoolExecutor(max_workers=1) as pool:
            racing = pool.submit(race)
            assert c.activate("east", new)["epoch"] == 2
            check("west", old, 1, 23)
            racing.result(timeout=30)
        check("east", new, 2, 13)
        assert call("east", old)["error"] == "conflict"
        assert ops["east"].send({"status": True})["decision"] == new
        assert ops["north"].send({"status": True})["decision"] == old
        c.command(*base, "--listen", "127.0.0.1:0", error="conflict")
        for name in ["west", "north"]:
            c.activate(name, new)
        c.delivery.rename(root / "disconnected")
        for name in c.members:
            check(name, new, 2, 13)
        (root / "disconnected").rename(c.delivery)
        # Restore the old computation without reusing its decision identity.
        restored = decide(first, 10, new)
        for name in c.members:
            c.activate(name, restored)
            check(name, restored, 3, 23)
            assert call(name, old)["error"] == "conflict"
            summary = ops[name].send({"drain": True})
            assert summary["event"] == "drained" and summary["listener"]["processed"] >= 3
            assert ops[name].process.wait(timeout=12) == 0

    with serve(c, "north", restored) as (op, send):
        assert send(dict(decision=restored, args=[3, 2]))["result"] == 5
        assert op.send({"status": True})["epoch"] == 3


def io(tools, root):
    root.mkdir()
    c = Cluster(tools, root)
    with Client(tools / "graph-mcp", c.db, "--allow-spec-changes") as session:
        program = create("echo", [], "i64", ["emit", ["byte", 0]], effects=["input", "output"])
        entry = stage(session.call, [program])["echo"]
    release = c.bundle(entry)
    sample = {"args": [], "input": "A", "expected": 65, "output": "A"}
    proposal = c.propose(release, None, sample=sample)["proposal"]
    votes = [(n, c.prepare(n, proposal, n == "east")) for n in c.members[:2]]
    decision = c.commit(proposal, votes)["decision"]
    c.activate("east", decision)
    with serve(c, "east", decision) as (_, send):
        req = {"decision": decision, "args": []}
        assert send(req) == {"ok": False, "error": "effects"}
        assert send(dict(req, input="")) == {"ok": False, "error": "bounds"}
        assert send(dict(req, input={"hex": "ff"})) == {
            "ok": True, "decision": decision, "epoch": 1, "member": "east",
            "result": 255, "output": {"hex": "ff"}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    tools = parser.parse_args().bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        exercise(tools, root)
        io(tools, root / "io")
