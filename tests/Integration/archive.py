"""Exercise file transfer, local verification and the two independent CI halves."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

cli = sys.argv[1]
handoff = Path(__file__).with_name("handoff.py")


def run(*words, payload="", status=0):
    p = subprocess.run([cli, *words], input=payload, text=True, capture_output=True, timeout=30)
    assert p.returncode == status, p
    return json.loads(p.stderr if status == 1 else p.stdout)


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    batch = root / "transfer"
    output = subprocess.check_output([sys.executable, handoff, "produce", cli, batch], text=True)
    pins = dict(line.split("=", 1) for line in output.splitlines())
    assert {p.name for p in batch.iterdir()} == {"cas", "program.gcs"}
    assert not list(batch.rglob("*.sqlite")) and not list(batch.rglob("*.gckey"))
    # Run the consumer from an isolated path with no examples directory.
    consumer = root / "consumer.py"
    shutil.copyfile(handoff, consumer)
    output = json.loads(subprocess.check_output([sys.executable, consumer, "consume", cli, batch,
                                                "--trust", pins["worker"], "--manifest", pins["manifest"],
                                                "--archive", pins["archive"]], text=True))
    assert output["execution"]["result"] == 42
    db, snap = root / "fresh.sqlite", batch / "program.gcs"
    # The release graph has the same portable file digest on all supported targets.
    assert pins["archive"] == "86a23c19b3bda0f90d21bbc20af4d179c0aaff63a343dbe40566c9bfc0c9f5be"
    assert run("snapshot", "import", db, snap, "--expect", "0" * 64, status=1)["error"] == "archive_digest"
    assert run("call", db, "graph.search")["total"] == 0
    # No imported cache here. A missing unit example must block publication.
    assert run("snapshot", "import", db, snap, "--policy", "tested",
               "--policy", "default", status=1)["error"] == "usage"
    blocked = run("snapshot", "import", db, snap, "--policy", "tested", status=2)
    assert not blocked["ok"] and "committed" not in blocked and blocked["stats"]["test_executions"] == 2
    assert run("call", db, "graph.history")["items"] == [1]
    run("call", db, "graph.branch", payload='{"name":"incoming"}')
    approved = run("snapshot", "import", db, snap, "--branch", "incoming", "--policy", "release",
                   "--expect", pins["archive"], "--no-cache")
    assert approved["ok"] and approved["stats"]["query_reused"] == 0
    assert approved["snapshot"] == output["snapshot"] and approved["nodes"] == 6
    assert run("call", db, "graph.search")["total"] == 0
    assert run("snapshot", "import", db, snap, "--branch", "incoming", status=1)["error"] == "conflict"
    first, second = root / "copy1.gcs", root / "copy2.gcs"
    run("snapshot", "export", db, first, "--branch", "incoming")
    run("snapshot", "export", db, second, "--snapshot", str(approved["committed"]))
    assert run("snapshot", "export", db, first, status=1)["error"] == "archive_io"
    assert first.read_bytes() == second.read_bytes() == snap.read_bytes()
    assert not list(root.glob(".graphc-*.tmp"))
