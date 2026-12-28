"""Tests for the GraphC adapter and the localhost publication boundary."""

import json
import os
from pathlib import Path
import tempfile
from threading import Thread
import unittest
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.request import urlopen

import server
from compiler import BuildError, build, encoded, graph_batch, proposal, run

DATA = {
    "title": "Tip calculator",
    "params": ["i64", "i64"],
    "result": "i64",
    "body": [["add", ["arg", 0], ["div", ["mul", ["arg", 0], ["arg", 1]], 100]]],
    "cases": [{"args": [1000, 20], "expected": 1200}, {"args": [999, 15], "expected": 1148}],
    "html": "<main><output id='total'></output></main>",
    "css": "main { padding: 2rem }",
    "js": "document.getElementById('total').value = String(await graph([999n, 15n]));",
}


class WorkbenchTest(unittest.TestCase):
    def test_build_and_reject_without_replacing_preview(self):
        with tempfile.TemporaryDirectory() as tmp:
            state = Path(tmp)
            state.chmod(0o755)
            (state / "previews").mkdir()
            good = build(DATA, state, "a" * 32, approved_spec="Round the tip down to whole cents.")
            self.assertEqual(good["cases"], 2)
            site = state / "previews" / good["id"]
            self.assertTrue((site / "app.wasm").read_bytes().startswith(b"\0asm"))
            published = (state / "latest.json").read_bytes()
            # First verify the failure inside the native worker, then reject malformed JavaScript.
            for patch in ({"cases": [DATA["cases"][0], {"args": [999, 15], "expected": 1149}]},
                          {"js": "document.@"}):
                with self.assertRaises(BuildError):
                    build(dict(DATA, **patch), state, "b" * 32)
                self.assertEqual((state / "latest.json").read_bytes(), published)
                self.assertFalse((state / "previews" / ("b" * 32)).exists())

    def test_warm_and_fresh_policy(self):
        graphc = os.environ.get("GRAPHC_BIN", "graphc")
        with tempfile.TemporaryDirectory() as tmp:
            db = str(Path(tmp) / "app.sqlite")
            argv = [graphc, "apply", db, "--allow-spec-changes", "--policy", "tested"]
            entry = "8c2f0f3f-0679-4c97-96c8-62ccda39b050"
            initial = json.loads(run(argv, data=encoded(graph_batch(proposal(DATA), entry))))
            self.assertTrue(initial["ok"])
            verify = [graphc, "verify", db, "--policy", "tested"]
            warm = json.loads(run(verify))
            fresh = json.loads(run([*verify, "--no-cache"]))
            self.assertTrue(warm["ok"] and fresh["ok"])
            self.assertEqual(warm["snapshot"], fresh["snapshot"])
            self.assertEqual(warm["results"], fresh["results"])
            self.assertEqual(warm["obligations"], fresh["obligations"])
            self.assertEqual(warm["stats"]["test_reused"], 2)
            self.assertEqual(warm["stats"]["test_executions"], 0)
            self.assertEqual(fresh["stats"]["test_executions"], 2)

    def test_zero_argument_cases_are_normalized(self):
        data = dict(DATA, params=[], body=7, cases=[{"args": [], "expected": 7}] * 2)
        self.assertEqual(len(proposal(data)["cases"]), 1)
        data["cases"][1] = {"args": [], "expected": 8}
        with self.assertRaisesRegex(BuildError, "one result"):
            proposal(data)

    def test_fractal_kernel_and_browser_worker(self):
        with tempfile.TemporaryDirectory() as tmp:
            state = Path(tmp)
            state.chmod(0o755)
            (state / "previews").mkdir()
            built = build({"template": "fractal", "initial": "julia"}, state, "f" * 32)
            preview = state / "previews" / built["id"]
            self.assertEqual(built["cases"], 6)
            self.assertIn('initialFractal = "julia"', (preview / "app.mjs").read_text())
            with server.ThreadingHTTPServer(("127.0.0.1", 0), server.Handler) as http:
                http.app = server.Workbench(state, None)
                host = f"127.0.0.1:{http.server_port}"
                url = f"http://{host}/{built['id']}/"
                with patch.multiple(server, PREVIEW=http.server_port, PORT_HOSTS={http.server_port: {host}}):
                    thread = Thread(target=http.serve_forever)
                    thread.start()
                    try:
                        with urlopen(url + "fractal-field.mjs", timeout=3) as worker:
                            self.assertEqual(worker.read(), (preview / "fractal-field.mjs").read_bytes())
                        with self.assertRaises(HTTPError) as rejected:
                            urlopen(url + "source.json", timeout=3)
                        with rejected.exception as response:
                            self.assertEqual(response.code, 404)
                    finally:
                        http.shutdown()
                        thread.join()

    def test_external_effect_and_duplicate_case_are_rejected(self):
        with self.assertRaisesRegex(BuildError, "external"):
            proposal(dict(DATA, body=["external", "host", ["arg", 0]]))
        with self.assertRaisesRegex(BuildError, "distinct"):
            proposal(dict(DATA, cases=[DATA["cases"][0], DATA["cases"][0]]))


if __name__ == "__main__":
    unittest.main()
