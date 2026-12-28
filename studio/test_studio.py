"""Integration tests against a matching graph-mcp on PATH."""
import json
import io
import subprocess
import sys
import threading
from pathlib import Path
from types import SimpleNamespace
import time
import unittest

from studio import Studio, Presenter, Handler, browser_value


class GraphTest(unittest.TestCase):
    def setUp(self):
        self.s = Studio("graph-mcp", ":memory:")
        self.addCleanup(self.s.close)
        self.s.demo()
        self.load()

    def load(self):
        self.state = self.s.dispatch("load", {})
        self.delay = next(n for n in self.state["graph"]["items"] if n["name"] == "Retry delay")

    def invoke(self, op, **args):
        return self.s.dispatch(op, dict(version=self.state["version"], id=self.delay["id"], **args))

    def test_inspector_shows_active_owner(self):
        claim = self.s.call("claim", id=self.delay["id"], owner="review-demo",
                            request_id="studio-owner", if_base=self.state["version"][0],
                            ttl_ms=30_000)
        self.assertEqual(self.invoke("inspect")["owner"], "review-demo")
        self.s.call("claim_release", id=self.delay["id"], owner="review-demo",
                    claim=claim["claim"])
        self.assertIsNone(self.invoke("inspect")["owner"])

    def test_graph(self):
        self.assertEqual(len(self.delay["dependencies"]), 2)
        self.assertEqual(self.delay["statuses"].count("proven"), 4)
        self.assertEqual(self.invoke("execute", args="[3]")["result"], 60000)
        self.assertTrue(self.invoke("inspect")["expressions"]["items"])
        self.assertTrue(self.invoke("diff", **{"from": 1})["items"])
        self.assertTrue(self.invoke("verify")["ok"])

    def test_reject_and_discard(self):
        edit = json.loads(self.invoke("inspect")["edit"])
        edit["changes"][0]["args"]["body"] = 0
        self.invoke("preview", proposal=json.dumps(edit))
        with self.assertRaises(ValueError):
            self.invoke("stage")
        self.load()
        self.invoke("stage")
        self.load()
        self.assertFalse(self.invoke("verify")["ok"])
        self.assertTrue(self.invoke("counterexamples")["items"])
        self.assertFalse(self.invoke("commit")["ok"])
        self.assertTrue(self.s.tx)
        self.invoke("discard")
        self.load()
        self.assertEqual(self.invoke("execute", args="[4]")["result"], -1)

    def test_commit(self):
        edit = json.loads(self.invoke("inspect")["edit"])
        args = edit["changes"][0]["args"]
        args["body"] = ["add", args["body"], 0]
        self.invoke("preview", proposal=json.dumps(edit))
        self.load()
        self.invoke("stage")
        self.load()
        self.assertTrue(self.invoke("verify")["ok"])
        self.assertEqual(self.invoke("commit")["committed"], 3)


class PresentationTest(unittest.TestCase):
    def test_stdio(self):
        script = "from presentation import Presenter; Presenter().serve(type('S',(),{'shutdown':lambda self:None})())"
        requests = [dict(jsonrpc="2.0", method=method, id=i) for i, method in
                    enumerate(["initialize", "tools/list", "tools/call"])]
        requests[-1]["params"] = {"name": "studio.state"}
        reply = subprocess.run([sys.executable, "-c", script], cwd=Path(__file__).parent,
                               text=True, capture_output=True, check=True,
                               input="".join(json.dumps(r) + "\n" for r in requests))
        init, tools, call = [json.loads(line)["result"] for line in reply.stdout.splitlines()]
        self.assertIn("tools", init["capabilities"])
        self.assertEqual([t["name"] for t in tools["tools"]], ["studio.state", "studio.show"])
        self.assertTrue(call["isError"])

    def test_http_boundary(self):
        class Connection:
            def makefile(self, mode, *args):
                return io.BytesIO(self.request)

            def sendall(self, data):
                self.response += bytes(data)

        server = SimpleNamespace(host="127.0.0.1:8123", token="secret", presenter=Presenter())
        for origin, token, status in [("http://example.org", "secret", 403),
                                      ("http://" + server.host, "wrong", 403),
                                      ("http://" + server.host, "secret", 200)]:
            conn = Connection()
            body = json.dumps(dict(op="poll", state={}))
            conn.request = (f"POST /rpc HTTP/1.0\r\nHost: {server.host}\r\nOrigin: {origin}\r\n"
                            f"X-Studio: {token}\r\nContent-Length: {len(body)}\r\n\r\n{body}").encode()
            conn.response = b""
            Handler(conn, ("127.0.0.1", 1), server)
            self.assertIn(str(status).encode(), conn.response.splitlines()[0])
        self.assertEqual(browser_value([2**63 - 1]), ["9223372036854775807"])

    def test_concurrent_views_and_stale_acknowledgement(self):
        presenter = Presenter()
        view = {"view_id": "left", "nodes": [{"id": "a"}], "version": [2, None, False]}
        other = dict(view, view_id="right")
        presenter.poll({"state": view})
        presenter.poll({"state": other})
        self.assertEqual(len(presenter.present("studio.state", {})["views"]), 2)
        with self.assertRaisesRegex(ValueError, "Choose a view_id"):
            presenter.present("studio.show", {"id": "a", "version": view["version"]})
        with self.assertRaisesRegex(ValueError, "Graph changed"):
            presenter.present("studio.show", {"view_id": "left", "id": "a",
                                               "version": [1, None, False]})

        errors = []

        def send():
            try:
                presenter.present("studio.show", {"view_id": "left", "id": "a",
                                                   "version": view["version"]})
            except ValueError as error:
                errors.append(str(error))

        thread = threading.Thread(target=send)
        thread.start()
        for _ in range(100):
            command = presenter.poll({"state": view})
            if command:
                break
            time.sleep(.01)
        self.assertEqual(presenter.poll({"state": other, "ack": command["seq"]}), {})
        self.assertTrue(thread.is_alive())
        presenter.poll({"state": dict(view, version=[3, None, False]), "ack": command["seq"]})
        thread.join(2)
        self.assertIn("Graph changed", errors[0])

    def test_show(self):
        server = Presenter()
        state = {"nodes": [{"id": "a"}], "version": [2, None, False]}
        server.poll({"state": state})
        self.assertEqual(server.present("studio.state", {}), state)
        for args in ({"id": "missing"}, {"view": "wrong"}, {"op": "commit"}):
            with self.assertRaises(ValueError):
                server.present("studio.show", args)
        result = []
        thread = threading.Thread(target=lambda: result.append(server.present(
            "studio.show", {"id": "a", "note": "Hello"})))
        thread.start()
        for _ in range(100):
            cmd = server.poll({"state": state})
            if cmd:
                break
            time.sleep(.01)
        self.assertEqual(cmd["note"], "Hello")
        self.assertFalse(result)
        server.poll({"state": dict(state, selected="a"), "ack": cmd["seq"]})
        thread.join(2)
        self.assertEqual(result[0]["selected"], "a")


if __name__ == "__main__":
    unittest.main()
