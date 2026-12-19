"""Exercise the private binary handshake without loading any native object."""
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
assert b"truncated" in send(word(100) + b"bad")
assert b"truncated" in send(word(5) + b"bad", "--profile")
assert b"mismatch" in send(header(13, b"wrong-implementation"), "--profile")
