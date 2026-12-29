"""Compare local byte-buffer lowering with the arena through isolated workers."""

import argparse
from pathlib import Path
import tempfile

from semantic_library import Client, uid


def local(i=0):
    return ["local", i]


def arg(i):
    return ["arg", i]


WRITE = ["let", ["push", local(), arg(0)],
         ["let", ["if", arg(3), ["push", local(1), 255], 0],
          ["let", ["put", local(2), arg(1), arg(2)],
           ["add", ["at", local(3), 0], ["length", local(3)]]]]]
RESET = ["if", ["eq", local(2), 0],
         ["let", ["mut", local(), ["push", local(), 71]], ["add", local(2), ["at", local(1), 0]]],
         ["assert", ["eq", ["length", local()], 0], local(1)]]

# Each body uses the same fixed-size allocation except grow, whose repeated
# append must remain on the arena path. Calls and views stay on that path too.
PROGRAMS = {
    "edit": (["i64", "i64", "i64", "bool"],
             ["let", ["alloc", "bytes", 4],
              ["let", ["mut", local(), WRITE],
               ["add", local(), ["add", ["capacity", local(1)], ["memory_used"]]]]]),
    "reset": (["i64"], ["fold", 16, arg(0), 0, ["let", ["alloc", "bytes", 4], RESET]]),
    "clear": ([], ["let", ["alloc", "bytes", 4],
                   ["mut", local(), ["let", ["push", local(), 255],
                    ["let", ["clear", local(1)],
                     ["let", ["push", local(2), 128], ["at", local(3), 0]]]]]]),
    "relocate": ([], ["let", ["alloc", "bytes", 3],
                      ["let", ["alloc", "bytes", 4],
                       ["let", ["mut", local(), ["push", local(), 65]],
                        ["let", ["drop", local(2)], ["at", local(2), 0]]]]]),
    "read-loop": (["i64"], ["let", ["alloc", "bytes", 4],
                            ["let", ["mut", local(), ["let", ["push", local(), 65], ["push", local(1), 66]]],
                             ["fold", 65536, arg(0), 0,
                              ["add", local(), ["at", local(3), ["rem", local(1), 2]]]]]]),
    "write-loop": (["i64"], ["let", ["alloc", "bytes", 4],
                             ["mut", local(), ["let", ["push", local(), 65],
                              ["fold", 65536, arg(0), 0, ["put", local(3), 0, 66]]]]]),
    "grow": (["i64"], ["let", ["alloc", "bytes", 1],
                       ["mut", local(), ["fold", 16, arg(0), 0, ["push", local(2), 65]]]]),
    "view": ([], ["let", ["alloc", "bytes", 4],
                  ["let", ["mut", local(), ["push", local(), 65]],
                   ["length", ["borrow", local(1)]]]]),
    "view-length": ([{"view": "bytes"}], ["length", arg(0)]),
    "call": ([], ["let", ["alloc", "bytes", 4],
                  ["let", ["mut", local(), ["push", local(), 65]],
                   ["call", uid("local-bytes-view-length"), ["borrow", local(1)]]]]),
}

CASES = [
    ("edit", [65, 0, 66, False], 52, 123),
    ("edit", [65, 1, 200, True], 53, 123),
    ("edit", [256, 0, 66, False], 51, "allocation"),
    ("edit", [256, 0, 66, False], 52, "byte_range"),
    ("edit", [65, -1, 256, False], 52, "bounds"),
    ("edit", [65, 1, 66, False], 52, "bounds"),
    ("edit", [65, 0, 256, False], 52, "byte_range"),
    ("clear", [], 52, 128),
    ("reset", [0], 0, 0),
    ("reset", [16], 52, 71),
    ("grow", [4], 52, 4),
    ("grow", [4], 50, "allocation"),
    ("view", [], 52, 1),
    ("call", [], 52, 1),
    ("relocate", [], 103, 65),
    ("read-loop", [16], 52, 1048),
    ("write-loop", [16], 52, 1),
]


def seed(client):
    tx = client.call("begin")["tx"]
    for name, (params, body) in PROGRAMS.items():
        client.call("create", tx=tx, id=uid("local-bytes-" + name), kind="function", payload={
            "interface": {"params": params, "result": "i64"}, "effects": ["memory"], "body": body})
    client.call("commit", tx=tx)


def observations(client):
    rows = []
    for name, args, budget, expected in CASES:
        fails = isinstance(expected, str)
        reply = client.call("execute", id=uid("local-bytes-" + name), args=args,
                            memory_bytes=budget, error=fails)
        if fails:
            assert reply["error"] == expected, reply
            rows.append((reply["error"], reply["location"]))
        else:
            assert reply["result"] == expected, reply
            rows.append((reply["result"], reply["memory"]))
    # Exercise all octets with both one- and two-byte states.
    inputs = [[value, 0, value, value % 2 == 0] for value in range(256)]
    batch = client.call("execute", id=uid("local-bytes-edit"), inputs=inputs, memory_bytes=52)
    assert batch["results"] == [value + 57 + (value % 2 == 0) for value in range(256)]
    assert batch["memory"] == [{"allocations": 1, "budget_bytes": 52, "peak_bytes": 52}] * 256
    return rows


def run(binary, db):
    options = ("--structured-only",)
    with Client(binary, db, *options) as baseline:
        seed(baseline)
        reference = observations(baseline)
    assert reference[0][1] == {"allocations": 1, "budget_bytes": 52, "peak_bytes": 52}
    assert reference[9][1] == {"allocations": 16, "budget_bytes": 52, "peak_bytes": 52}

    entry = uid("local-bytes-edit")
    with Client(binary, db, *options, "-O3") as portable:
        assert "alloca i8" not in portable.call("compile", id=entry, emit="llvm_ir")["ir"]
        assert portable.call("validate_translation", id=entry)["status"] == "proven"
        reference_object = portable.call("compile", id=entry)["items"]
        backend = {"triple": "x86_64-pc-linux-gnu", "request": {"stage": "backend"}}
        assert portable.call("validate_translation", id=entry, **backend)["status"] == "proven"

    for profile in ("-O3", "-Ohost"):
        preview = (*options, profile, "--local-byte-buffers")
        promoted = ("edit", "reset", "clear", "relocate", "read-loop")
        with Client(binary, db, *preview) as fast:
            expected_profile = "host" if profile == "-Ohost" else "portable"
            assert fast.call("describe", topic="policy")["runtime_profile"] == expected_profile + "-local-byte-buffers"
            for name in PROGRAMS:
                subject = uid("local-bytes-" + name)
                result = fast.call("compile", id=subject, emit="llvm_ir")
                assert ("alloca i8" in result["ir"]) == (name in promoted), name
                if name in promoted:
                    proof = fast.call("validate_translation", id=subject)
                    assert proof["status"] == "proven", (name, proof)
                if name == "clear":
                    # The normal reservation and release still call the runtime.
                    assert result["ir"].count("call void @graphc_memory(") == 2, result["ir"]
            assert observations(fast) == reference
            if profile == "-O3":
                proof = fast.call("validate_translation", id=entry, **backend)
                assert proof["status"] == "proven" and proof["machine_code_checked"], proof
            warm = fast.call("compile", id=entry)
            assert warm["stats"]["compilation_executions"] == 0
            assert warm["items"] != reference_object
            warm_proof = fast.call("validate_translation", id=entry)
            assert warm_proof["status"] == "proven" and not warm_proof["stats"]["solver_checks"]
        with Client(binary, db, *preview, "--no-cache") as fresh:
            rebuilt = fresh.call("compile", id=entry)
            assert rebuilt["stats"]["compilation_executions"] == 1
            assert rebuilt["items"] == warm["items"]
            assert observations(fresh) == reference
            fresh_proof = fresh.call("validate_translation", id=entry)
            assert fresh_proof["status"] == "proven" and fresh_proof["stats"]["solver_checks"]
            assert fresh_proof["modules"] == warm_proof["modules"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        run(args.bin.resolve() / "graph-mcp", Path(work) / "buffers.sqlite")
