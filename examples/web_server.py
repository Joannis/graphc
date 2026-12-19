#!/usr/bin/env python3
"""Author a GraphC HTTP service through MCP. No Python process serves requests."""

import argparse
import json
from pathlib import Path

from agent import Client

PAGE = (
    '<!doctype html>\n<html lang="en"><meta charset="utf-8"><title>GraphC</title>'
    '<body><h1>Hello from GraphC 👋</h1><p>Try <a href="/count">/count</a>.</p></body></html>\n'
)
BODY_LIMIT = 65536
SEND_MS = 5000
EVENT, COUNT, FIRST = ["arg", 0], ["arg", 1], ["local", 0]


def send_requirements(signature, timeout):
    """Find a proven action constructor by the exact record the supervisor expects."""
    action = signature["interface"]["result"]["record"]["action"]
    fields = {
        "handle": ["arg", 0],
        "kind": ["literal", action["record"]["kind"], "send"],
        "limit": 0,
        "timeout_ms": timeout,
    }
    return {
        "params": [action["record"]["handle"], "i64"],
        "output": action,
        "effects": "pure",
        "requires": ["eq", ["arg", 1], timeout],
        "ensures": ["eq", ["result"], ["record", fields]],
        "evidence": ["unit", "formal_proof"],
    }


def changes(call):
    service = call("describe", topic="service")
    signature = service["entry"]

    def select(**request):
        found = call("stdlib.find", **request)
        if found["total"] != 1:
            key = request.get("capability", "send action")
            raise RuntimeError(
                f"Expected one applicable {key} implementation. Run graphc init "
                f"in a fresh project. {found.get('obligations', [])}"
            )
        return found["items"][0]

    def find(key, requires=True):
        return select(capability=key, requires=requires, evidence=["unit"])

    advance = find("net.advance")
    send = select(**send_requirements(signature, SEND_MS))
    read = find("http.read_request", ["eq", ["arg", 0], BODY_LIMIT])
    complete = ["eq", ["field", ["arg", 1], "status"], 200]
    route = find("http.route", complete)
    body = find("http.body", complete)
    header = find("http.header", complete)
    query = find("http.query", complete)
    decode = find("http.url_decode")
    response = find("http.response_head")
    begin = find("http.begin_response")
    extra = find("http.write_header")
    finish = find("http.finish_headers")
    respond = find("http.respond")
    decimal = find("string.format_i64")

    def invoke(implementation, *args):
        return ["call", implementation["subject"], *args]

    def match(method, path):
        types = route["signature"]["params"]
        return invoke(
            route, ["input_view"], FIRST, ["literal", types[2], method], ["literal", types[3], path]
        )

    def media(name):
        return ["literal", response["signature"]["params"][1], name]

    def prefix(status, mime, size):
        return invoke(response, status, media(mime), size)

    def serve_page(path, value, otherwise):
        return ["if", ["or", match("GET", path), match("HEAD", path)], value, otherwise]

    # Echo a request identifier on the HTML page. Header values are byte
    # spans in the original snapshot. They never enter the HTML template.
    name = ["literal", header["signature"]["params"][2], "X-Request-ID"]
    start = ["field", FIRST, "start"]
    value = ["slice", ["input_view"], start, ["field", FIRST, "count"]]
    missing = ["literal", header["signature"]["result"]["error"], "not_found"]
    request_id = [
        "let",
        invoke(header, ["input_view"], FIRST, name),
        [
            "if",
            ["is_ok", FIRST],
            ["let", ["unwrap", FIRST], invoke(extra, name, value)],
            ["assert", ["eq", ["unwrap_error", FIRST], missing], 0],
        ],
    ]
    html = [
        "add",
        invoke(begin, 200, media("html"), len(PAGE.encode())),
        ["add", request_id, invoke(finish)],
    ]
    page = [
        "add",
        html,
        ["if", ["field", FIRST, "head"], 0, ["emit_text", PAGE]],
    ]
    count = [
        "let",
        invoke(decimal, COUNT),
        [
            "add",
            prefix(200, "text", ["length", FIRST]),
            ["if", ["field", ["local", 1], "head"], 0, ["emit_bytes", FIRST]],
        ],
    ]
    # In GET and HEAD the entire query is one URI component. POST uses
    # the binary body instead. Both paths produce an owned byte buffer.
    decoded = ["let", invoke(query, ["input_view"], FIRST), invoke(decode, ["borrow", FIRST])]
    post = match("POST", "/echo")
    echo = [
        "let",
        ["if", post, invoke(body, ["input_view"], FIRST), decoded],
        invoke(respond, 200, media("binary"), ["borrow", FIRST], ["field", ["local", 1], "head"]),
    ]
    echo_route = ["or", post, ["or", match("GET", "/echo"), match("HEAD", "/echo")]]
    fallback = ["if", echo_route, echo, prefix(404, "text", 0)]
    routes = serve_page("/", page, serve_page("/count", count, fallback))
    more = invoke(advance, EVENT)
    reply = invoke(send, ["field", EVENT, "peer"], SEND_MS)
    reject = ["if", ["eq", FIRST, 0], more, ["let", prefix(FIRST, "text", 0), reply]]
    handle = [
        "let",
        invoke(read, BODY_LIMIT),
        [
            "if",
            ["is_ok", FIRST],
            ["let", ["unwrap", FIRST], ["let", routes, reply]],
            ["let", ["unwrap_error", FIRST], reject],
        ],
    ]

    def on(kind):
        tag = signature["interface"]["params"][0]["record"]["kind"]
        return ["eq", ["field", EVENT, "kind"], ["literal", tag, kind]]

    step = [
        "record",
        {
            "action": ["if", on("received"), handle, more],
            "state": ["if", on("sent"), ["add", COUNT, 1], COUNT],
        },
    ]
    operations = [
        {
            "op": "graph.create",
            "args": {
                "kind": "function",
                "name": "main",
                "id": "$serve",
                "payload": {**signature, "body": step},
            },
        }
    ]

    def test(event, state, data, action, next_state, output=""):
        operations.append(
            {
                "op": "graph.add_test",
                "args": {
                    "subject": "$serve",
                    "args": [event, state],
                    "input": data,
                    "expected": {"action": action, "state": next_state},
                    "expected_output": output,
                },
            }
        )

    start = service["start"]
    peer = {"generation": 2, "nonce": 77}
    received = {
        **start,
        "kind": "received",
        "port": 8080,
        "peer": peer,
        "listener": {"generation": 1, "nonce": 12},
    }
    reply = {"handle": peer, "kind": "send", "limit": 0, "timeout_ms": SEND_MS}
    test(start, 0, "", {**reply, "kind": "bind", "handle": start["peer"], "timeout_ms": 0}, 0)
    partial = {"handle": peer, "kind": "receive", "limit": 16384, "timeout_ms": 5000}
    test({**received, "size": 3}, 7, "GET", partial, 7)
    req = "GET /count HTTP/1.1\r\nHost: localhost\r\n\r\n"
    test(
        {**received, "size": len(req)},
        42,
        req,
        reply,
        42,
        "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: 2\r\n\r\n42",
    )
    req = "HEAD / HTTP/1.1\r\nHost: localhost\r\nx-request-id:\tref-5  \r\n\r\n"
    test(
        {**received, "size": len(req)},
        42,
        req,
        reply,
        42,
        "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/html; charset=utf-8\r\n"
        f"Content-Length: {len(PAGE.encode())}\r\nX-Request-ID: ref-5\r\n\r\n",
    )
    req = "GET /echo?a%20b+%25 HTTP/1.1\r\nHost: localhost\r\n\r\n"
    test(
        {**received, "size": len(req)},
        42,
        req,
        reply,
        42,
        "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/octet-stream\r\n"
        "Content-Length: 5\r\n\r\na b+%",
    )
    test(
        {**received, "kind": "sent", "size": 100},
        42,
        "",
        {**reply, "kind": "close", "timeout_ms": 0},
        43,
    )
    return operations


def author(client):
    call = client.call
    if call("search", kind="function", text="main", match="name")["total"]:
        raise RuntimeError("The project already has a main function.")
    operations = changes(call)
    review = call("preview", changes=operations)
    tx = call("begin")["tx"]
    call("stage_review", tx=tx, review=review["review"])
    verified = call("verify", tx=tx)
    published = call("commit", tx=tx)
    return {
        "entry": review["refs"]["serve"],
        "snapshot": published["snapshot"],
        "obligations": verified["obligations"],
        "stats": verified["stats"],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, help="directory containing graph-mcp")
    parser.add_argument("--project", type=Path, help="defaults to the current GraphC project")
    args = parser.parse_args()
    binary = args.bin / "graph-mcp" if args.bin else "graph-mcp"
    flags = ["--project", args.project] if args.project else []
    with Client(
        binary, None, *flags, "--structured-only", "--allow-spec-changes", "--policy", "tested"
    ) as client:
        print(json.dumps(author(client)))


if __name__ == "__main__":
    main()
