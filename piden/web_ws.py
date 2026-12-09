"""Minimal RFC 6455 WebSocket: handshake, masked client frames, text/ping/pong/close. Standard library only."""

import base64
import hashlib
import struct

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAX_PAYLOAD = 4096

OP_CONT, OP_TEXT, OP_BIN, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x2, 0x8, 0x9, 0xA


class WSError(Exception):
    """A protocol problem; .code is the close code to send (0 = just drop the connection)."""

    def __init__(self, code, message=""):
        Exception.__init__(self, message)
        self.code = code


def key_ok(key):
    try:
        return len(base64.b64decode(key, validate=True)) == 16
    except Exception:
        return False


def accept_key(key):
    return base64.b64encode(hashlib.sha1((key + GUID).encode("ascii")).digest()).decode("ascii")


def encode_frame(opcode, payload=b""):
    """A server frame: FIN set, never masked."""
    n = len(payload)
    if n < 126:
        head = struct.pack("!BB", 0x80 | opcode, n)
    elif n < 65536:
        head = struct.pack("!BBH", 0x80 | opcode, 126, n)
    else:
        head = struct.pack("!BBQ", 0x80 | opcode, 127, n)
    return head + payload


def _read_exact(rfile, n):
    buf = b""
    while len(buf) < n:
        chunk = rfile.read(n - len(buf))
        if not chunk:
            raise WSError(0, "connection closed")
        buf += chunk
    return buf


def read_frame(rfile, max_payload=MAX_PAYLOAD):
    """-> (opcode, payload bytes, fin). Raises WSError for anything a well-behaved browser never sends."""
    b0, b1 = _read_exact(rfile, 2)
    fin = bool(b0 & 0x80)
    if b0 & 0x70:
        raise WSError(1002, "reserved bits")
    opcode = b0 & 0x0F
    if not b1 & 0x80:
        raise WSError(1002, "client frames must be masked")
    n = b1 & 0x7F
    if n == 126:
        n = struct.unpack("!H", _read_exact(rfile, 2))[0]
    elif n == 127:
        n = struct.unpack("!Q", _read_exact(rfile, 8))[0]
    if opcode >= 0x8 and (n > 125 or not fin):
        raise WSError(1002, "bad control frame")
    if n > max_payload:
        raise WSError(1009, "frame too big")
    mask = _read_exact(rfile, 4)
    data = bytearray(_read_exact(rfile, n)) if n else bytearray()
    if n:
        # XOR with the repeating mask, done with big integers (fast enough in pure Python)
        m = (mask * (n // 4 + 1))[:n]
        data = (int.from_bytes(data, "big") ^ int.from_bytes(m, "big")).to_bytes(n, "big")
    return opcode, bytes(data), fin
