"""Check the contradiction, approval and assumption boundaries of the promise form."""

import json
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from promises import PromiseMCP, Promises, fields, tool


class PromiseTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        name = "examples/promises/recording-access"
        for suffix in (".json", ".body.json"):
            path = root / (name + suffix)
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(tool.ROOT / (name + suffix), path)
        patches = patch.object(tool, "ROOT", root)
        patches.start()
        self.addCleanup(patches.stop)
        self.p = Promises(root / (name + ".json"), "graph-mcp")
        self.version, self.record = self.p.read()

    def test_examples_supply_a_witness_without_running_the_implementation(self):
        draft = fields(self.record)
        draft["examples"] += [{"name": "Allow outsiders", "when": {"member": False}, "allow": True}]
        result = self.p.dispatch("check", {"version": self.version, "draft": draft})
        self.assertEqual(result["status"], "contradiction")
        first = result["conflicts"][0]
        self.assertEqual(first["examples"], ["Someone outside the organization is blocked", "Allow outsiders"])
        self.assertFalse(first["inputs"]["member"])
        self.p.fleet = Path("unused")
        with self.assertRaisesRegex(ValueError, "Resolve the contradictions"):
            self.p.apply({"version": self.version, "draft": draft, "request_update": True})
        self.assertEqual(self.p.read()[0], self.version)

    def test_mcp_proposal_marks_assumptions_and_requires_apply(self):
        draft = fields(self.record)
        draft["allow_when"] = [draft["allow_when"][0] | {"grant_current": True}]
        draft["assumptions"] = [*draft["assumptions"], "The grant service reports expiry immediately."]
        mcp = PromiseMCP(self.p)
        reply = mcp.handle({"method": "tools/call", "params": {"name": "promise.propose", "arguments": {
            "version": self.version, "draft": draft, "summary": "Require valid permission."}}})
        self.assertFalse(reply["isError"], reply)
        proposal = reply["structuredContent"]
        self.assertEqual(proposal["check"]["status"], "disproven")
        self.assertFalse(proposal["check"]["example"]["inputs"]["grant_current"])
        self.assertEqual(self.p.read()[0], self.version)
        self.assertEqual(self.p.state()["proposal"]["id"], proposal["id"])
        self.p.apply({"version": self.version, "proposal": proposal["id"]})
        saved = self.p.read()[1]
        self.assertIn("AI assumption: The grant service reports expiry immediately.", saved["assumptions"])
        self.assertTrue(saved["allow_when"][0]["grant_current"])
        with self.assertRaisesRegex(ValueError, "suggestion has changed"):
            self.p.apply({"version": self.version, "proposal": proposal["id"]})

    def test_version_one_upgrades_when_examples_are_added(self):
        first = {key: value for key, value in self.record.items() if key != "examples"}
        first["format"] = "graphc.promise/1"
        self.p.path.write_text(json.dumps(first), encoding="utf-8")
        version, initial = self.p.read()
        self.p.apply({"version": version, "draft": fields(initial) | {"examples": []}})
        version, initial = self.p.read()
        self.assertEqual(initial["format"], "graphc.promise/1")
        self.p.apply({"version": version, "draft": fields(self.record)})
        self.assertEqual(self.p.read()[1]["format"], "graphc.promise/2")


if __name__ == "__main__":
    unittest.main()
