"""Exercise the private binary handshake without loading any native object."""
import socket
import struct
import subprocess
import sys


def send(packet, *options):
    reply = subprocess.run([sys.argv[1], *options], input=packet, stdout=subprocess.PIPE,
                           check=True, timeout=10).stdout
    assert reply.startswith(b"GCV\x01\x06") and len(reply) <= 4096
    assert b"protocol" in reply and b"worker" in reply, reply
    return reply


def word(value):
    return struct.pack(">I", value)


def text(value):
    return word(len(value)) + value


def header(version, implementation):
    payload = (b"GCV\x01\x06" + word(2) + text(b"version") + b"\x03"
               + struct.pack(">q", version) + text(b"worker") + b"\x04"
               + text(implementation))
    return word(len(payload)) + payload


for version in range(1, 10):
    reply = send(header(version, b"wrong-implementation"))
    assert b"implementation mismatch" in reply, reply
assert b"oversized" in send(word(1024 * 1024 + 1))
assert b"invalid accelerator request" in send(b"x" * (1024 * 1024 + 1), "--metal")
assert b"truncated" in send(word(100) + b"bad")
assert b"truncated" in send(word(5) + b"bad", "--profile")
assert b"mismatch" in send(header(13, b"wrong-implementation"), "--profile")


def encode(value):
    if isinstance(value, bytes):
        return b"\x04" + text(value)
    if isinstance(value, int):
        return b"\x03" + struct.pack(">q", value)
    if isinstance(value, list):
        return b"\x05" + word(len(value)) + b"".join(encode(v) for v in value)
    return b"\x06" + word(len(value)) + b"".join(
        text(k.encode()) + encode(v) for k, v in sorted(value.items()))


tag = reply.split(b"worker\x04")[-1]
count = struct.unpack(">I", tag[:4])[0]
implementation = tag[4:4+count]
assert len(implementation) == count > 0
template = {"worker": implementation, "format": b"graphc.metal/2", "threads": 2,
            "columns": [[1, 2, 3, 4], [9, 10]], "input_words": [2, 1],
            "output_words": 2, "source": b"invalid"}

if sys.platform == "darwin":
    # Every malformed shape must fail before driver initialization. No
    # device program is compiled in this test, even on a host with Metal.
    for change, message in [
            (dict(format=b"graphc.metal/1"), b"implementation mismatch"),
            (dict(worker=b"wrong-implementation"), b"implementation mismatch"),
            (dict(threads=0), b"grid size"),
            (dict(threads=257), b"grid size"),
            (dict(output_words=65), b"grid size"),
            (dict(output_words=0), b"grid size"),
            (dict(input_words=[2]), b"grid size"),
            (dict(input_words=[1, 1]), b"inconsistent Metal grid"),
            (dict(input_words=[64, 1], columns=[[0]*128, [1, 2]]), b"inconsistent Metal grid"),
            (dict(input_words=[0, 1], columns=[[], [0, 1]]), b"inconsistent Metal grid"),
            (dict(columns=[[1, 2, 3, 4], [9, 2**32]]), b"invalid Metal word")]:
        packet = b"GCV\x01" + encode({**template, **change})
        answer = subprocess.run([sys.argv[1], "--metal"], input=packet, stdout=subprocess.PIPE,
                                check=True, timeout=10).stdout
        assert message in answer, answer
else:
    # Use the supervisor's full-duplex transport. A worker that replies
    # without reading the whole request can reset the socket on exit.
    for change, message in [({}, b"device_unavailable"),
                            ({"worker": b"wrong-implementation"}, b"implementation mismatch")]:
        packet = b"GCV\x01" + encode({**template, "source": b" " * (256 * 1024), **change})
        parent, child = socket.socketpair()
        with parent, child, subprocess.Popen([sys.argv[1], "--metal"], stdin=child,
                                             stdout=child) as process:
            child.close()
            try:
                parent.settimeout(10)
                parent.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
                parent.sendall(packet)
                parent.shutdown(socket.SHUT_WR)
                with parent.makefile("rb") as stream:
                    answer = stream.read(4097)
                assert process.wait(timeout=10) == 0
            finally:
                if process.poll() is None:
                    process.kill()
            assert answer.startswith(b"GCV\x01\x06") and len(answer) <= 4096
            assert message in answer and implementation in answer, answer
