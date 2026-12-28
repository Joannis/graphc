"""Negative controls using real isolated sessions and the critical gate."""
import argparse
import sys
import tempfile
import unittest
from pathlib import Path

from run import INC, NAMES, ROOT, Channel, backend, encode, seed


class Controls(unittest.TestCase):
    binary = ROOT / "build/dev"

    def test_mcp(self):
        binary = self.binary
        with tempfile.TemporaryDirectory() as work:
            db = Path(work) / "negative.sqlite"
            seed(binary, db, "edit")
            with backend(binary, db) as client:
                agent = Channel(client.call, NAMES)
                query = '[["q","increment"]]'
                h, _, original = agent.send(query)[0]
                self.assertEqual(original, ["add", "x", 1])
                self.assertEqual(agent.expression(original), ["add", ["arg", 0], 1])
                evidence = agent.send('[["e",0]]')[0]
                self.assertEqual(evidence["body"], ["add", ["arg", 0], 1])
                nested = agent.send('[["q","twice"]]')[0][2]
                self.assertEqual(nested, ["call", INC, ["call", INC, "x"]])
                before = client.sequence
                for bad in ("[", "{}", chr(0xd800), " " * 8193, "[]", '[["commit"]]',
                            '[["v"]]' * 2, encode([["v"]] * 9),
                            encode([["m", h, ["call", h, True]]]),
                            encode([["t", h, 0, 2**63]]), encode([["e", -1]])):
                    self.assertEqual(agent.send(bad)[-1][0], "error")
                    self.assertFalse(agent.ready)
                self.assertEqual(client.sequence, before)

                # Inject an unsupported domain through the trusted test harness.
                # The agent grammar itself does not allow choosing a precondition.
                unsupported = client.call("equivalence", tx=agent.tx, id=INC, requires=False)
                self.assertEqual(unsupported["status"], "unsupported")
                self.assertFalse(unsupported["ok"])
                self.assertFalse(unsupported["reusable"])
                self.assertEqual(agent.send(query)[0][2], original)

                bad = agent.send(encode([["m", h, ["add", "x", 2]], ["v"]]))
                self.assertEqual(bad[0][0], "staged")
                self.assertEqual(bad[1][0], "error")
                self.assertFalse(agent.ready)
                report = agent.send(encode([["e", bad[1][-1]]]))[0]
                self.assertFalse(report["ok"])
                self.assertIn("disproven", {r["status"] for r in report["results"]})
                self.assertEqual(agent.send(encode([["m", h, 0]])), [["error", "stale"]])
                new = agent.send(query)[0][0]
                fixed = agent.send(encode([["m", new, ["add", "x", 1]], ["v"]]))
                self.assertEqual(fixed[-1][0], "verified")
                self.assertTrue(agent.ready)
                agent.close()
                self.assertFalse(agent.ready)
                self.assertEqual(agent.send(query), [["error", "closed"]])

            with backend(binary, db) as fresh:
                other = Channel(fresh.call, NAMES)
                self.assertEqual(other.send(query)[0][2], original)
                self.assertEqual(other.send(encode([["p", h]])), [["error", "stale"]])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("--bin", type=Path, default=Controls.binary)
    options, remaining = parser.parse_known_args()
    Controls.binary = options.bin
    unittest.main(argv=[sys.argv[0], *remaining])
