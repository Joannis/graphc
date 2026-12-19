"""Exercise gated multi-site rollout, disconnection, recovery and signed rollback."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from evidence_exchange import fixture
from flow import a, b, create
from service import Client
from specializations import stage


class Cluster:
    def __init__(self, tools, root):
        self.tools = tools
        self.cli = tools / "graphc"
        self.root = root
        self.db = root / "source.sqlite"
        self.delivery = root / "transfer"
        self.policy = root / "policy.json"
        self.control = root / "control"
        self.config = root / "fleet.json"
        self.members = ["east", "west", "north"]
        self.keys = {n: root / (n + ".gckey") for n in self.members + ["issuer", "operator"]}
        self.pins = {n: self.command("cache", "keygen", key)["worker"] for n, key in self.keys.items()}
        self.fleet = {"format": "graphc.fleet/1", "name": "example",
                      "issuer": self.pins["issuer"], "coordinator": self.pins["operator"],
                      "quorum": 2, "audits": 1, "required": ["east"],
                      "members": {n: self.pins[n] for n in self.members}}
        self.config.write_text(json.dumps(self.fleet))
        self.flags = []
        self.probe = root / "probe.json"
        self.operator = [self.control, self.delivery, "--fleet", self.config,
                         "--sign", self.keys["operator"]]

    def command(self, *args, error=None, body=None, race=False):
        result = subprocess.run([self.cli, *args], cwd=self.root, timeout=60, capture_output=True,
                                input=json.dumps(body) if body is not None else "", text=True)
        if race:
            assert result.returncode in (0, 1)
        else:
            assert result.returncode == int(error is not None), (args, result.stderr, result.stdout[:512])
        data = json.loads(result.stderr if result.returncode else result.stdout)
        if error:
            assert data["error"] == error, (args, data)
        return data

    def bundle(self, entry):
        with Client(self.tools / "graph-mcp", self.db, *self.flags) as session:
            review = session.call("release_plan", id=entry)
        pack = self.command("release", "pack", self.db, self.delivery, "--sign", self.keys["issuer"],
                            "--root", entry, "--if-review", review["review"], *self.flags)
        assert not pack["stats"]["query_executions"]
        return pack["release"]

    def propose(self, release, expected, last="none", sample=None, **extra):
        self.probe.write_text(json.dumps(sample or {"args": [7, 3], "expected": expected}))
        return self.command("deploy", "propose", *self.operator, "--release", release,
                            "--previous", last, "--probe", self.probe, **extra)

    def transfer(self, name):
        site = self.root / ("incoming-" + name)
        shutil.copytree(self.delivery, site, dirs_exist_ok=True)
        return site

    def prepare(self, name, proposal, audit=False, extra=(), **kwargs):
        site = self.transfer(name)
        ready = self.command("deploy", "prepare", self.root / name, site, "--fleet", self.config,
                             "--sign", self.keys[name], "--proposal", proposal,
                             *(["--audit"] if audit else []), *self.flags, *extra, **kwargs)
        if not kwargs:
            receipt = ready["receipt"]
            shutil.copyfile(site / receipt, self.delivery / receipt)
            assert ready["stats"]["query_executions"] == 0
            assert ready["stats"]["jit_links"] == int(not ready["replayed"])
            if audit and not ready["replayed"]:
                assert ready["audit_stats"]["query_reused"] == 0
                assert ready["audit_stats"]["compilation_executions"] > 0
            return receipt
        return ready

    def commit(self, proposal, votes, **kwargs):
        votes = [arg for name, receipt in votes for arg in ("--ready", name + "=" + receipt)]
        return self.command("deploy", "commit", *self.operator, "--proposal", proposal, *votes, **kwargs)

    def recover(self, proposal, destination, **kwargs):
        return self.command("deploy", "recover", self.control, destination, *self.operator[2:],
                            "--proposal", proposal, **kwargs)

    def activate(self, name, decision, **kwargs):
        return self.command("deploy", "activate", self.root / name, self.transfer(name),
                            "--fleet", self.config, "--decision", decision, *self.flags, **kwargs)

    def status(self, name):
        return self.command("deploy", "status", self.root / name, "--fleet", self.config)

    def invoke(self, name, decision, request=None, **kwargs):
        result = self.command("deploy", "run", self.root / name, "--fleet", self.config,
                              "--decision", decision, *self.flags,
                              body=request or {"args": [11, 6]}, **kwargs)
        if not kwargs:
            assert result["stats"]["query_executions"] == 0
            assert result["stats"]["jit_links"] == 1
        return result


def exercise(tools, root):
    c = Cluster(tools, root)
    ids, policy = fixture(tools / "graph-mcp", c.db, False)
    c.policy.write_text(json.dumps(policy))
    c.flags = ["--policy-file", c.policy]
    entry = ids["plus"]
    first = c.bundle(entry)
    proposal = c.propose(first, 10)["proposal"]
    for change in [{"quorum": 0}, {"quorum": 4}, {"audits": 10}, {"required": ["unknown"]},
                   {"members": {"a": c.pins["east"], "b": c.pins["east"]}},
                   {"coordinator": c.pins["issuer"]}, {"wildcard": True}]:
        c.config.write_text(json.dumps({**c.fleet, **change}))
        c.command("deploy", "status", c.control, "--fleet", c.config, error="deployment")
    c.config.write_text(json.dumps({**c.fleet, "audits": 0}))
    c.command("deploy", "status", c.control, "--fleet", c.config, error="untrusted")
    c.config.write_text(json.dumps(c.fleet))
    c.command("deploy", "propose", *c.operator[:-1], c.keys["east"], "--release", first,
              "--previous", "none", "--probe", c.probe, error="untrusted")
    c.prepare("east", proposal, extra=["-O2"], error="release_environment")
    east = c.prepare("east", proposal)
    west = c.prepare("west", proposal)
    c.commit(proposal, [("east", east)], error="quorum")
    c.commit(proposal, [("east", east), ("east", east)], error="usage")
    c.commit(proposal, [("east", east), ("north", west)], error="untrusted")
    c.commit(proposal, [("east", east), ("west", west)], error="quorum")
    north = c.prepare("north", proposal, True)
    c.commit(proposal, [("west", west), ("north", north)], error="quorum")
    assert c.status("control")["generation"] == 0 and not c.status("east")["active"]
    c.invoke("east", proposal, error="conflict")
    # Upgrade an unaudited receipt. A lost acknowledgement must reproduce
    # the exact signature without rerunning the probe or the audit.
    audit = c.prepare("east", proposal, True)
    assert audit != east
    (c.delivery / audit).unlink()
    (root / "incoming-east" / audit).unlink()
    assert c.prepare("east", proposal, True) == audit
    votes = [("east", audit), ("west", west)]
    c.recover(proposal, c.delivery, error="not_committed")
    result = c.commit(proposal, votes)
    active = result["decision"]
    assert result["epoch"] == 1 and not result["replayed"]
    assert result["receipts"] == dict(votes)
    # Lose the transfer records between committing and publishing. The
    # authority can re-issue exactly its own decision without a sender.
    records = {n: (c.delivery / n).read_bytes() for n in (proposal, audit, west, first, active)}
    for n in records:
        (c.delivery / n).unlink()
    recovered = c.recover(proposal, c.delivery)
    assert recovered == {**result, "replayed": True}
    assert all((c.delivery / n).read_bytes() == data for n, data in records.items())
    (c.delivery / active).unlink()
    retry = c.commit(proposal, reversed(votes))
    assert retry["decision"] == active and retry["replayed"]
    for site in c.members:
        assert c.activate(site, active)["epoch"] == 1
        assert c.activate(site, active)["replayed"]
    # No access to the release producer, other replicas or original files.
    c.delivery.rename(root / "unavailable")
    for site in c.members:
        shutil.rmtree(root / ("incoming-" + site))
        assert c.invoke(site, active)["result"] == 17
    (root / "unavailable").rename(c.delivery)
    c.propose(c.bundle(ids["step"]), 0, active, error="interface_mismatch")
    c.propose(first, 10, error="conflict")
    c.command("deploy", "run", root / "east", "--fleet", c.config, "--decision",
              active, body={"args": [1, 2]}, error="release_environment")

    def change(op):
        with Client(tools / "graph-mcp", c.db, *c.flags) as agent:
            tx = agent.call("begin")["tx"]
            agent.call("mutate", id=entry, tx=tx, body=[op, a, b])
            agent.call("commit", tx=tx)
        return c.bundle(entry)

    second = change("sub")
    wrong = c.propose(second, 9, active)["proposal"]
    c.prepare("east", wrong, error="health")
    assert c.invoke("east", active)["result"] == 17
    third = change("mul")
    contenders = []
    for package, answer in ((second, 4), (third, 21)):
        p = c.propose(package, answer, active)["proposal"]
        east = c.prepare("east", p, True)
        west = c.prepare("west", p)
        c.commit(p, [("east", audit), ("west", west)], error="readiness")
        contenders.append((p, [("east", east), ("west", west)]))

    def race(candidate):
        return c.commit(*candidate, race=True)

    before = set(c.delivery.iterdir())
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(race, contenders))
    failed, = [r for r in results if "error" in r]
    assert failed["error"] == "conflict", results
    winner, = [r for r in results if "decision" in r]
    assert winner["epoch"] == 2
    new = winner["decision"]
    assert set(c.delivery.iterdir()) - before == {c.delivery / new}
    loser, = [p for p, _ in contenders if p != winner["proposal"]]
    c.recover(loser, c.delivery, error="not_committed")
    recovered_dir = root / "earlier"
    recovered_dir.mkdir()
    assert c.recover(proposal, recovered_dir)["decision"] == active
    assert {p.name for p in recovered_dir.iterdir()} == set(records)
    assert c.status("control")["active"]["decision"] == new
    answer = 5 if winner["release"] == second else 66
    c.activate("north", new, error="not_prepared")
    assert c.activate("east", new)["epoch"] == 2
    assert c.invoke("east", new)["result"] == answer
    c.invoke("east", active, error="conflict")
    c.activate("east", active, error="conflict")
    # A lagging replica is still able to serve the old pinned decision.
    assert c.invoke("north", active)["result"] == 17
    c.prepare("north", winner["proposal"])
    for name in ["west", "north"]:
        assert c.activate(name, new)["epoch"] == 2
        assert c.invoke(name, new)["result"] == answer
    # A rollback is a new, checked generation, never a serial rewind.
    rollback = c.propose(first, 10, new)["proposal"]
    votes = [(name, c.prepare(name, rollback, name == "east")) for name in c.members]
    restored = c.commit(rollback, votes[:2])
    assert restored["epoch"] == 3 and restored["previous"] == new
    for name in c.members:
        assert c.activate(name, restored["decision"])["epoch"] == 3
        assert c.invoke(name, restored["decision"])["result"] == 17
        assert c.status(name)["active"]["release"] == first
    # Damage a retained document after disconnection. The replica must
    # revalidate its local authorization before selecting any worker object.
    (root / "east" / votes[0][1]).write_bytes(b"damaged")
    c.invoke("east", restored["decision"], error="cache_digest")
    assert c.invoke("west", restored["decision"])["result"] == 17


def io(tools, root):
    root.mkdir()
    c = Cluster(tools, root)
    with Client(tools / "graph-mcp", c.db, "--allow-spec-changes") as session:
        identity = create("copy", [], "i64", ["fold", 64, ["input_length"], 0,
                          ["emit", ["byte", ["local", 1]]]], effects=["input", "output"])
        entry = stage(session.call, [identity])["copy"]
    release = c.bundle(entry)
    sample = {"args": [], "input": "test", "expected": 116, "output": "test"}
    p = c.propose(release, None, sample=sample)["proposal"]
    votes = [(n, c.prepare(n, p, n == "east")) for n in c.members[:2]]
    decision = c.commit(p, votes)["decision"]
    c.activate("east", decision)
    result = c.invoke("east", decision, {"args": [], "input": {"hex": "00ff"}})
    assert result["output"] == {"hex": "00ff"} and result["result"] == 255
    c.invoke("east", decision, {"args": []}, error="effects")
    c.invoke("east", decision, {"args": [], "input": "x" * 65}, error="bounds")
    assert c.invoke("east", decision, {"args": [], "input": "ok"})["output"] == "ok"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    tools = parser.parse_args().bin.resolve()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        exercise(tools, root)
        io(tools, root / "io")
