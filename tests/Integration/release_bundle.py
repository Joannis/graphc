"""Sign a reviewed snapshot and verify an exact, portable release offline."""
import argparse
import json
from pathlib import Path
import shutil
import tempfile

from analysis_policy import command
from evidence_exchange import fixture
from service import Client


def main(tools, root, browser):
    cli, mcp = tools / "graphc", tools / "graph-mcp"
    src, key, gate = root / "source.sqlite", root / "operator.gckey", root / "policy.json"
    delivery, received = root / "delivery", root / "received"
    ids, policy = fixture(mcp, src, browser)
    gate.write_text(json.dumps(policy))
    options = ["--policy-file", gate, "--jobs", "3"]
    entry = ids["plus"]

    def run(*args, **kwargs):
        return command(cli, root, *args, **kwargs)

    issuer = run("cache", "keygen", key)["worker"]
    different = run("cache", "keygen", root / "other.gckey")["worker"]
    with Client(mcp, src, *options) as session:
        call = session.call
        assert call("describe", topic="release")["format"] == "graphc.release-plan/1"
        tx = call("begin")["tx"]
        call("release_plan", id=entry, tx=tx, error=True)
        call("release_plan", id=entry, policy="default", error=True)
        call("release_plan", id=entry, sign=str(key), error=True)
        call("abort", tx=tx)
        plan = call("release_plan", id=entry)
        assert plan["ok"] and plan["entry"] == entry and plan["analyses"] == len(policy["analyses"])
        assert plan["units"] == 1 and plan["stats"]["query_executions"] > 0
        warm = call("release_plan", id=entry)
        assert warm["review"] == plan["review"] and warm["stats"]["query_executions"] == 0
        with Client(mcp, src, *options, "--no-cache") as other:
            fresh = other.call("release_plan", id=entry)
            assert fresh["review"] == plan["review"]
            assert fresh["stats"]["solver_checks"] and fresh["stats"]["query_reused"] == 0
        pack = ["release", "pack", src, delivery, *options, "--sign", key,
                "--root", entry, "--if-review"]
        assert run(*pack, "0"*64, status=1)["error"] == "conflict" and not delivery.exists()
        bundle = run(*pack, plan["review"])
        assert bundle["issuer"] == issuer and bundle["stats"]["query_executions"] == 0
        assert bundle["plan"] == {k: v for k, v in plan.items() if k not in ("review", "ok", "stats")}
        assert run(*pack, plan["review"])["release"] == bundle["release"]
        exported = run("snapshot", "export", src, root / "view.gcs")
        assert plan["archive"] == exported["archive"]
        assert (delivery / plan["archive"]).read_bytes() == (root / "view.gcs").read_bytes()
        # Metadata is part of the transfer, while evidence and executable
        # artifacts depend on semantic revisions.
        tx = call("begin")["tx"]
        call("mutate", id=entry, name="renamed", tx=tx)
        call("commit", tx=tx)
        renamed = call("release_plan", id=entry)
        for field in ("evidence", "artifact", "interface", "snapshot"):
            assert plan[field] == renamed[field], field
        assert renamed["archive"] != plan["archive"] and renamed["review"] != plan["review"]
        assert run(*pack, plan["review"], status=1)["error"] == "conflict"
        assert run(*pack, plan["review"], "--snapshot", str(bundle["commit"]))["release"] == bundle["release"]
        assert run(*pack, renamed["review"])["release"] != bundle["release"]

    # Copy only the immutable, digest-named objects, with no producer
    # database, working tree, private key or policy file in the bundle.
    shutil.copytree(delivery, received)
    assert all(len(p.name) == 64 and p.is_file() for p in received.iterdir())
    select = [received, bundle["release"], "--trust", issuer]
    show = run("release", "show", *select)
    assert show["plan"] == bundle["plan"]
    assert run("release", "show", *select[:-1], different, status=1)["error"] == "untrusted"
    assert run("release", "show", received, bundle["batch"],
               "--trust", issuer, status=1)["error"] == "cache_digest"
    check = ["release", "verify", *select]
    for args in [[], [*options, "-O2"], [*options, "--timeout-ms", "12000"]]:
        assert run(*check, *args, status=1)["error"] == "release_environment"
    assert run(*check, *options, "--no-cache", status=1)["error"] == "usage"
    for extra in [[], ["--audit"]]:
        result = run(*check, *options, *extra)
        assert result["ok"] and result["audited"] == bool(extra)
        assert result["stats"]["query_executions"] == result["stats"]["jit_links"] == 0
        assert result["stats"]["query_reused"] > 0 and result["records"] == bundle["records"]
        if extra:
            stats = result["audit_stats"]
            assert stats["solver_checks"] > 0 and stats["compilation_executions"] > 0
            assert stats["query_reused"] == 0
    for digest in (bundle["release"], bundle["batch"], plan["archive"]):
        file = received / digest
        content = file.read_bytes()
        file.write_bytes(content[:-1])
        run(*check, *options, status=1)
        file.write_bytes(content)
    assert run(*check, *options)["ok"]
    # A store which accepts someone else's work cannot sign a new release.
    second = root / "second.sqlite"
    run("cache", "import", second, received, bundle["batch"], "--trust", issuer)
    run("snapshot", "import", second, received / plan["archive"], "--allow-spec-changes", *options)
    denied = run("release", "pack", second, root / "denied", *options, "--sign", key,
                 "--root", entry, "--if-review", plan["review"], status=1)
    assert denied["error"] == "cache_origin" and not (root / "denied").exists()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--browser", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        main(options.bin.resolve(), Path(work), options.browser)
