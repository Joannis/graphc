"""Live I/O, explicit authorization, replay, worker failures and evidence reuse."""

import argparse
import copy
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def provider(mode, log):
    """Test endpoint. No flags, paths or environment come from the graph."""
    assert "GRAPHC_PRIVATE_TEST" not in os.environ
    request = json.load(sys.stdin)
    assert set(request) == {"name", "args"}
    with open(log, "a", encoding="utf-8") as calls:
        print(json.dumps(request), file=calls)
    if mode == "fail":
        print("PRIVATE ERROR", file=sys.stderr)
        sys.exit(5)
    if mode == "bad":
        print('{"result":"PRIVATE RESULT"}')
    elif mode == "duplicate":
        print('{"result":1,"result":2}')
    elif mode == "extra":
        print('{"result":1,"debug":true}')
    elif mode == "text":
        print("PRIVATE garbage")
    elif mode == "oversize":
        print("x" * 70000)
    elif mode == "slow":
        time.sleep(20)
    elif mode == "hang":
        # A child still holding the socket must be included in the budget.
        if not os.fork():
            time.sleep(20)
            sys.exit(0)
    elif mode == "echo":
        print(json.dumps({"result": request["args"][0]}))
    else:
        raise ValueError(mode)


if sys.argv[1] == "--provider":
    provider(*sys.argv[2:])
    sys.exit(0)


examples = Path(__file__).resolve().parents[2] / "examples"
sys.path.insert(0, str(examples))
from agent import Client

parser = argparse.ArgumentParser()
parser.add_argument("--bin", type=Path, required=True)
tools = parser.parse_args().bin
server = tools / "graph-mcp"
name = "sensors.temperature"
sensor = {"params": ["u32"], "result": "f64"}
sensor_caps = {name: sensor}
os.environ["GRAPHC_PRIVATE_TEST"] = "PRIVATE"


def command(*args, request=None, error=None, denied=False):
    run = subprocess.run(
        [tools / "graphc", *args],
        check=False,
        input=json.dumps(request) if request is not None else "",
        capture_output=True,
        text=True,
        timeout=60,
    )
    if error:
        assert run.returncode == 1 and not run.stdout, (args, run)
        result = json.loads(run.stderr)
        assert result["error"] == error and "PRIVATE" not in run.stderr, (args, result)
        return result
    assert run.returncode == (2 if denied else 0) and not run.stderr, (
        args,
        run.stderr,
        run.stdout[:1500],
    )
    return json.loads(run.stdout)


def write(path, data):
    path.write_text(json.dumps(data), encoding="utf-8")
    return path


def grant_file(work, mode, interface=sensor, budget=3, timeout=8000, operation=name):
    return write(
        work / "grant.json",
        {
            "format": "graphc.capabilities/1",
            "grants": {
                operation: {
                    "interface": interface,
                    "command": [
                        sys.executable,
                        "-I",
                        str(Path(__file__).resolve()),
                        "--provider",
                        mode,
                        str(work / "log"),
                    ],
                    "max_calls": budget,
                    "timeout_ms": timeout,
                }
            },
        },
    )


def cli(work, db):
    readings = write(work / "readings.json", {"42": 20.0})
    grant = write(
        work / "sensor.json",
        json.loads(
            subprocess.check_output(
                [sys.executable, examples / "sensor_provider.py", "--grant", readings]
            )
        ),
    )
    changes = json.loads((examples / "sensor.json").read_text())
    created = command("apply", db, "--allow-spec-changes", request=changes)
    assert created["ok"]
    assert created["stats"]["external_replayed"] == 1
    assert created["stats"]["external_calls"] == 0
    run = ["run", db]
    command(*run, "--", "42", error="capability_denied")
    command(*run, "--capabilities", grant, "--replay", grant, error="usage")
    command("verify", db, "--capabilities", grant, error="usage")
    command("build", db, "--replay", grant, error="usage")
    command(*run, "--capabilities", readings, "--", "42", error="grant")
    command(*run, "--capabilities", grant, "--", "-1", error="type")
    first = command(*run, "--capabilities", grant, "--", "42")
    assert first["result"] == 68.0
    assert first["external"]["mode"] == "live"
    assert first["stats"]["external_calls"] == 1 and first["stats"]["external_replayed"] == 0
    assert first["replay"] == changes["changes"][1]["args"]["replay"]
    tape = work / "private.json"
    command(*run, "--record", tape, "--", "42", error="usage")
    saved_run = command(*run, "--capabilities", grant, "--record", tape, "--", "42")
    assert saved_run["recorded"] and "replay" not in saved_run
    assert json.loads(tape.read_bytes()) == first["replay"]
    assert not tape.stat().st_mode & 0o077
    command(*run, "--capabilities", grant, "--record", tape, "--", "42", error="file")
    write(readings, {"42": 10.0})
    second = command(*run, "--capabilities", grant, "--", "42")
    assert second["result"] == 50.0 and first["snapshot"] == second["snapshot"]
    assert second["external"]["digest"] != first["external"]["digest"]
    assert second["stats"]["compilation_executions"] == 0 and second["stats"]["external_calls"] == 1
    fresh = command(*run, "--capabilities", grant, "--no-cache", "--", "42")
    assert fresh["result"] == second["result"] and fresh["replay"] == second["replay"]
    readings.unlink()
    assert command(*run, "--replay", tape, "--", "42")["result"] == 68.0
    tampered = write(work / "changed.json", dict(first, replay=second["replay"]))
    command(*run, "--replay", tampered, "--", "42", error="replay")
    saved = write(work / "saved.json", first)
    for extra in [[], ["-O2", "--no-cache"]]:
        actual = command(*run, *extra, "--replay", saved, "--", "42")
        assert actual["result"] == first["result"]
        assert actual["external"] == dict(first["external"], mode="replay")
        assert actual["stats"]["external_calls"] == 0 and actual["stats"]["external_replayed"] == 1
    bad = command(*run, "--replay", saved, "--", "41", error="replay_mismatch")
    assert bad["location"] == {"field": "body", "path": "/1/1", "operation": "external"}
    assert bad["case"] == 0 and bad["site"] == 3 and bad["node"] == first["entry"]
    verified = command("verify", db, "--verbose")
    stats = verified["stats"]
    assert stats["external_replayed"] == stats["jit_links"] == stats["test_executions"] == 0
    uncached = command("verify", db, "--verbose", "--no-cache")
    assert uncached["stats"]["external_replayed"] == 1 and uncached["stats"]["external_calls"] == 0
    assert uncached["results"] == verified["results"]
    assert command("build", db)["units"] == 1
    for option in ("--exe", "--out", "--library"):
        path = work / "no-adapter"
        command("build", db, option, path, error="capability")
        assert not path.exists()
    return first


def failures(work, db):
    log = work / "log"
    for interface, operation in [({"params": ["i32"], "result": "f64"}, name), (sensor, "other")]:
        grant = grant_file(work, "echo", interface, operation=operation)
        command("run", db, "--capabilities", grant, "--", "42", error="capability_denied")
        assert not log.exists()
    for mode, code in [
        ("fail", "capability_failed"),
        ("bad", "capability_response"),
        ("duplicate", "capability_response"),
        ("extra", "capability_response"),
        ("text", "capability_response"),
        ("oversize", "capability_response"),
        ("slow", "capability_timeout"),
        ("hang", "capability_timeout"),
    ]:
        grant = grant_file(work, mode, timeout=1000 if mode in {"slow", "hang"} else 8000)
        destination = work / "failure.json"
        error = command(
            "run",
            db,
            "--timeout-ms",
            "15000",
            "--capabilities",
            grant,
            "--record",
            destination,
            "--",
            "42",
            error=code,
        )
        assert not destination.exists()
        assert error["case"] == 0 and error["location"]["path"] == "/1/1"
        assert not {"replay", "output", "result"}.intersection(error)
    assert log.exists()
    log.unlink()


def sessions(work, db, live):
    grant = grant_file(work, "echo", budget=2)
    log = work / "log"
    replay = live["replay"]
    node = live["entry"]
    with Client(
        server, db, "--capabilities", grant, "--no-cache", "--timeout-ms", "15000"
    ) as client:
        call = client.call
        fields = call("describe", topic="capabilities")
        assert fields["grants"][name] == {"interface": sensor, "max_calls": 2, "timeout_ms": 8000}
        assert "command" not in json.dumps(fields) and str(work) not in json.dumps(fields)
        assert (
            call("execute", entry="fahrenheit", args=[42], error=True)["error"]
            == "capability_denied"
        )
        error = call("execute", id=node, args=[42], live=True, replay=replay, error=True)
        assert error["error"] == "field"
        assert call("execute", id=node, args=[42], command=["echo"], error=True)["error"] == "field"
        data = call("query", id=node, fields=["capabilities", "resolved_capabilities", "payload"])
        assert data["capabilities"] == data["resolved_capabilities"] == sensor_caps
        entry = call("exports", verbose=True)["items"][0]
        assert entry["capabilities"] == sensor_caps and entry["requires_worker"]
        assert "c_function" not in entry
        site = call("expressions", id=node, operation="external", verbose=True)
        assert site["scope"]["capabilities"] == sensor_caps
        assert site["items"][0]["path"] == "/1/1" and site["items"][0]["capability"] == name
        assert call("execute", id=node, args=[42], replay=replay)["result"] == live["result"]
        bad = copy.deepcopy(replay)
        bad["calls"][0]["result"] = False
        for rejected in (bad, dict(replay, capabilities={}), dict(replay, format="old")):
            assert (
                call("execute", id=node, args=[42], replay=rejected, error=True)["error"]
                == "replay"
            )
        tx = call("begin")["tx"]
        # A grant for the first operation cannot authorize a different
        # operation, even when the latter sits in an untaken branch.
        partial = copy.deepcopy(data["payload"])
        partial["capabilities"]["other"] = sensor
        partial["body"] = ["if", True, partial["body"], ["external", "other", ["arg", 0]]]
        extra = call("create", tx=tx, kind="function", payload=partial)["id"]
        denied = call("execute", tx=tx, id=extra, args=[42], live=True, error=True)
        assert denied["error"] == "capability_denied" and denied["node"] == extra
        assert not log.exists()
        call("abort", tx=tx)
        tx = call("begin")["tx"]
        assert (
            call("add_test", tx=tx, subject=node, args=[42], expected=68, error=True)["error"]
            == "replay"
        )
        assert (
            call("add_test", tx=tx, subject=node, args=[42], expected=68, replay=bad, error=True)[
                "error"
            ]
            == "replay"
        )
        replaced = dict(data["payload"], capabilities={**sensor_caps, "other": sensor})
        assert call("mutate", id=node, tx=tx, payload=replaced, error=True)["error"] == "protected"
        plan = call(
            "extract",
            tx=tx,
            id=node,
            if_revision=data["revision"],
            name="helper",
            expression_id=site["items"][0]["expression_id"],
        )
        assert plan["capabilities"] == sensor_caps
        helper = plan["helper"]["id"]
        assert (
            call("query", id=helper, tx=tx, fields=["capabilities"])["capabilities"] == sensor_caps
        )
        assert call("execute", id=node, tx=tx, args=[42], replay=replay)["result"] == live["result"]
        tx_test = call(
            "add_test",
            tx=tx,
            subject=node,
            args=[42],
            expected=68,
            replay=replay,
            suite="integration",
        )
        assert call("query", tx=tx, id=tx_test["id"], fields=["replay"])["replay"] == replay
        stats = call("verify", tx=tx)["stats"]
        assert stats["external_replayed"] == 2 and stats["external_calls"] == 0
        call("abort", tx=tx)
        assert not log.exists()
        rows = [[10], [20]]
        batch = call("execute", id=node, inputs=rows, live=True)
        assert batch["results"] == [50, 68] and batch["stats"]["external_calls"] == 2
        assert [x["case"] for x in batch["replay"]["calls"]] == [0, 1]
        assert [json.loads(x) for x in log.read_text().splitlines()] == [
            {"name": name, "args": item} for item in rows
        ]
        copy_run = call("execute", id=node, inputs=rows, replay=batch["replay"])
        assert (
            copy_run["results"] == batch["results"] and copy_run["stats"]["external_replayed"] == 2
        )
        error = call("execute", id=node, inputs=rows + [[30]], live=True, error=True)
        assert error["error"] == "capability_limit" and error["case"] == 2
        assert not {"replay", "results", "outputs"}.intersection(error)
        assert len(log.read_text().splitlines()) == 4
        # The complete batch is type checked before any side effects.
        call("execute", id=node, inputs=[[1], [True]], live=True, error=True)
        assert len(log.read_text().splitlines()) == 4
        log.unlink()

    with Client(server, db, "--structured-only") as client:
        call = client.call
        assert call("describe", topic="capabilities")["grants"] == {}
        assert (
            call("execute", id=node, args=[1], live=True, error=True)["error"]
            == "capability_denied"
        )
        assert call("execute", id=node, args=[42], replay=replay)["result"] == live["result"]
        assert not log.exists()


def structured(work, db):
    typ = {
        "record": {
            "label": {"string": 16},
            "count": "u64",
            "values": {"vector": "f32", "capacity": 4},
        }
    }
    interface = {"params": [typ], "result": typ}
    grant = grant_file(work, "echo", interface, operation="data.echo")
    data = {"label": "line\n$word🌍", "count": 2**64 - 1, "values": [0.1, -2.5]}
    with Client(server, db, "--capabilities", grant, "-O2", "--timeout-ms", "15000") as client:
        call = client.call
        tx = call("begin")["tx"]
        linked = {"params": [{"ref": "$word"}], "result": {"ref": "$word"}}
        payload = {
            "interface": interface,
            "effects": [],
            "capabilities": {"data.echo": linked},
            "body": ["external", "data.echo", ["arg", 0]],
        }
        changes = [
            {"op": "graph.create", "args": {"kind": "function", "id": "$echo", "payload": payload}},
            {
                "op": "graph.create",
                "args": {
                    "kind": "type",
                    "id": "$word",
                    "payload": {"format": "graphc.type/1", "layout": typ},
                },
            },
        ]
        plan = call("preview", tx=tx, changes=changes)
        node = plan["refs"]["echo"]
        call("stage_review", tx=tx, review=plan["review"])
        info = call("query", id=node, tx=tx, fields=["resolved_capabilities", "dependencies"])
        assert info["resolved_capabilities"] == {"data.echo": interface}
        assert info["dependencies"] == [{"target": plan["refs"]["word"], "kind": "layout"}]
        observed = call("execute", tx=tx, id=node, args=[data], live=True)
        result = observed["result"]
        assert result["count"] == data["count"] and result["label"] == data["label"]
        assert result["values"] == [0.10000000149011612, -2.5]
        assert (
            call("execute", tx=tx, id=node, args=[data], replay=observed["replay"])["result"]
            == result
        )
        call("abort", tx=tx)


def byte_stream(work):
    log = work / "log"
    log.unlink(missing_ok=True)
    db = work / "writer.db"
    interface = {"params": ["i64"], "result": "i64"}
    grant = grant_file(work, "echo", interface, operation="device.write")
    payload = {
        "interface": interface,
        "effects": ["input", "output"],
        "capabilities": {"device.write": interface},
        "body": [
            "let",
            ["emit", ["byte", 0]],
            ["let", ["external", "device.write", ["arg", 0]], ["emit", ["local", 0]]],
        ],
    }
    change = {"op": "graph.create", "args": {"kind": "function", "payload": payload}}
    command("apply", db, request={"changes": [change]})
    recording = work / "writer.json"

    def run(*options):
        return subprocess.run(
            [tools / "graphc", "run", db, "--stdin", "--stdout", *options],
            input=b"A",
            capture_output=True,
            check=False,
            timeout=40,
        )

    live = ["--capabilities", grant, "--record", recording]
    failed = run(*live, "--", "300")
    assert failed.returncode and not failed.stdout and not recording.exists()
    assert json.loads(failed.stderr)["error"] == "byte_range"
    assert json.loads(log.read_bytes())["args"] == [300]
    first = run(*live, "--", "66")
    assert first.returncode == 0 and not first.stderr and first.stdout == b"AB"
    replayed = run("--replay", recording, "--", "66")
    assert replayed.returncode == 0 and not replayed.stderr and replayed.stdout == first.stdout
    assert len(log.read_text().splitlines()) == 2


def round_trip(work, db, live):
    archive = work / "sensor.gcs"
    restored = work / "restored.db"
    command("snapshot", "export", db, archive)
    assert b"sensor_provider.py" not in archive.read_bytes()
    key, cache = work / "signer.gckey", work / "cache"
    worker = command("cache", "keygen", key)["worker"]
    signed = command("cache", "export", db, cache, "--sign", key)
    accepted = command("cache", "import", restored, cache, signed["manifest"], "--trust", worker)
    assert accepted["inserted"] == signed["records"] > 0
    snapshot = command("snapshot", "import", restored, archive, "--allow-spec-changes")
    assert snapshot["snapshot"] == live["snapshot"]
    assert snapshot["stats"]["test_executions"] == snapshot["stats"]["external_replayed"] == 0
    cold = command("verify", restored, "--no-cache", "--verbose")
    assert cold["stats"]["external_replayed"] == 1
    assert command("verify", restored, "--verbose")["results"] == cold["results"]
    replay = write(work / "tape.json", live["replay"])
    assert command("run", restored, "--replay", replay, "--", "42")["result"] == 68.0
    command("run", restored, "--", "42", error="capability_denied")


def merging(work):
    db = work / "merge.db"
    interface = {"params": ["i64"], "result": "i64"}
    read = ["external", "device.read", ["arg", 0]]
    caps = {"device.read": interface}
    payload = {
        "interface": interface,
        "effects": [],
        "capabilities": caps,
        "body": ["sub", read, 2],
    }
    with Client(server, db, "--allow-spec-changes") as client:
        call = client.call
        tx = call("begin")["tx"]
        node = call("create", tx=tx, kind="function", payload=payload)["id"]
        call("commit", tx=tx)
        for branch, reason, changed in [
            (
                "extra",
                "capabilities",
                dict(payload, capabilities={**caps, "device.write": interface}),
            ),
            ("swap", "incompatible_move", dict(payload, body=["sub", 2, read])),
            ("arg", None, dict(payload, body=["sub", ["external", "device.read", 42], 2])),
        ]:
            call("branch", name=branch)
            tx = call("begin", branch=branch)["tx"]
            call("mutate", tx=tx, id=node, payload=changed)
            call("commit", tx=tx)
            tx = call("begin")["tx"]
            call("mutate", tx=tx, id=node, body=["sub", read, 3])
            result = call("merge", tx=tx, source=branch, error=bool(reason))
            expected = read
            if reason:
                assert result["conflicts"] == [node]
                assert result["conflict_details"][0]["reason"] == reason
            else:
                assert result["staged"] == 1
                expected = ["external", "device.read", 42]
            actual = call("query", tx=tx, id=node, fields=["body", "capabilities"])
            assert actual["body"] == ["sub", expected, 3] and actual["capabilities"] == caps
            call("abort", tx=tx)


def release(work):
    log = work / "log"
    log.unlink(missing_ok=True)
    grant = grant_file(work, "echo")
    spec = json.loads((examples / "sensor.json").read_text())
    source, unit, module = spec["changes"]
    app = copy.deepcopy(source)
    app["args"].update(id="$app", name="main")
    app["args"]["payload"]["body"] = ["call", "$read", ["arg", 0]]
    module["args"]["payload"]["interface"]["exports"]["fahrenheit"]["target"] = "$app"
    integration = copy.deepcopy(unit)
    integration["args"].update(subject="$app", suite="integration")
    spec["changes"].extend([app, integration])
    db = work / "release.db"
    checked = [db, "--policy", "release", "-O2"]
    cold = command("apply", *checked, "--allow-spec-changes", request=spec)
    assert cold["stats"]["reproduction_compilations"] == cold["stats"]["external_replayed"] == 2
    warm = command("verify", *checked, "--verbose")
    assert warm["reproducible_artifacts"] == cold["reproducible_artifacts"]
    assert warm["stats"]["query_executions"] == warm["stats"]["external_replayed"] == 0

    live = ["--capabilities", grant, "--", "10"]
    rejected = command("run", db, "--policy", "critical", "-O2", *live, denied=True)
    assert any(item["error"] == "missing_contract" for item in rejected["diagnostics"])
    assert not log.exists()
    run = command("run", *checked, *live)
    fresh = command("run", *checked, "--no-cache", *live)
    assert run["verified_policy"] == fresh["verified_policy"] == "release"
    assert run["result"] == fresh["result"] == 50.0
    assert run["stats"]["compilation_executions"] == run["stats"]["external_replayed"] == 0
    assert fresh["stats"]["external_replayed"] == 2
    assert run["stats"]["external_calls"] == fresh["stats"]["external_calls"] == 1
    assert [json.loads(row) for row in log.read_text().splitlines()] == [
        {"name": name, "args": [10]}
    ] * 2


with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    db = work / "sensor.db"
    observation = cli(work, db)
    failures(work, db)
    sessions(work, db, observation)
    structured(work, db)
    byte_stream(work)
    round_trip(work, db, observation)
    merging(work)
    release(work)
