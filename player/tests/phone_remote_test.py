#!/usr/bin/env python3
"""Phone remote: access key, browsing, commands, isolation, and the QR picture."""
import http.client
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from urllib.parse import quote

IPC, RELAY, PHONE = 29282, 29283, 29284


def call(method, path, key=None):
    conn = http.client.HTTPConnection("127.0.0.1", PHONE, timeout=5)
    conn.request(method, path, headers={"X-Vintendo-Key": key} if key else {})
    reply = conn.getresponse()
    body = reply.read()
    conn.close()
    return reply.status, body, reply


def data(method, path, key):
    status, body, _ = call(method, path, key)
    assert status == 200, (path, status, body)
    return json.loads(body)


def qr_text(path):
    """Decode a version 4-M QR PNG written by qr_code.hpp, checking its error correction."""
    raw = open(path, "rb").read()
    assert raw[:8] == b"\x89PNG\r\n\x1a\n"
    at, idat, width = 8, b"", 0
    while at < len(raw):
        size, kind = struct.unpack(">I4s", raw[at:at + 8])
        body = raw[at + 8:at + 8 + size]
        assert struct.unpack(">I", raw[at + 8 + size:at + 12 + size])[0] == zlib.crc32(kind + body)
        if kind == b"IHDR":
            width = struct.unpack(">I", body[:4])[0]
        elif kind == b"IDAT":
            idat += body
        at += 12 + size
    pixels, stride, n = zlib.decompress(idat), width * 4 + 1, 33
    scale = width // (n + 8)
    dark = [[pixels[((y + 4) * scale + scale // 2) * stride + 1 + ((x + 4) * scale + scale // 2) * 4] < 128
             for x in range(n)] for y in range(n)]
    for y in range(width):  # quiet zone
        for x in range(width):
            if not (4 * scale <= x < width - 4 * scale and 4 * scale <= y < width - 4 * scale):
                assert pixels[y * stride + 1 + x * 4] == 255
    finder = ["1111111", "1000001", "1011101", "1011101", "1011101", "1000001", "1111111"]
    for ox, oy in ((0, 0), (n - 7, 0), (0, n - 7)):
        assert ["".join("01"[dark[oy + y][ox + x]] for x in range(7)) for y in range(7)] == finder
    # Both format copies must say level M, mask 0 (0x5412), read MSB first.
    first = [(0, 8), (1, 8), (2, 8), (3, 8), (4, 8), (5, 8), (7, 8), (8, 8), (8, 7), (8, 5), (8, 4), (8, 3), (8, 2), (8, 1), (8, 0)]
    second = [(8, n - 1 - i) for i in range(7)] + [(n - 8 + i, 8) for i in range(8)]
    for places in (first, second):
        assert int("".join("01"[dark[y][x]] for x, y in places), 2) == 0x5412

    def reserved(x, y):
        return (x < 9 and y < 9) or (x >= n - 8 and y < 9) or (x < 9 and y >= n - 8) or x == 6 or y == 6 or \
            (24 <= x <= 28 and 24 <= y <= 28)
    bits, x, up = [], n - 1, True
    while x > 0:
        if x == 6:
            x -= 1
        for y in (range(n - 1, -1, -1) if up else range(n)):
            for cx in (x, x - 1):
                if not reserved(cx, y):
                    bits.append(dark[y][cx] ^ ((cx + y) % 2 == 0))
        up, x = not up, x - 2
    words = [int("".join("01"[b] for b in bits[i * 8:i * 8 + 8]), 2) for i in range(100)]
    blocks = [words[b:64:2] + words[64 + b::2] for b in (0, 1)]
    exp, value = [], 1
    for _ in range(255):
        exp.append(value)
        value = (value << 1) ^ (0x11D if value & 0x80 else 0)
    log = {v: i for i, v in enumerate(exp)}
    for block in blocks:
        for power in range(18):
            total = 0
            for word in block:  # Horner at alpha^power
                total = (exp[(log[total] + power) % 255] if total else 0) ^ word
            assert total == 0, "QR error correction does not check"
    payload = blocks[0][:32] + blocks[1][:32]
    stream = "".join(f"{w:08b}" for w in payload)
    assert stream[:4] == "0100"
    size = int(stream[4:12], 2)
    return bytes(int(stream[12 + i * 8:20 + i * 8], 2) for i in range(size)).decode()


def main():
    daemon = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-phone-") as root:
        runtime, config = os.path.join(root, "runtime"), os.path.join(root, "music.conf")
        with open(config, "w", encoding="utf-8") as f:
            f.write("smb=1\nserver=localhost\nshare=music\n")
        os.chmod(config, 0o666)  # as FTP leaves it; must still load, and become private
        proc = subprocess.Popen([daemon, "--test-root", runtime, "--config", config, "--ipc-port", str(IPC),
                                 "--relay-port", str(RELAY), "--phone-port", str(PHONE)],
                                env=dict(os.environ, VUI_SMB_FIXTURE="1", VUI_SMB_STRESS="1"),
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 8
            while True:
                try:
                    status, page, reply = call("GET", "/")
                    break
                except OSError:
                    assert time.monotonic() < deadline, "phone remote did not start"
                    time.sleep(.05)
            assert status == 200 and b"Play POD" in page and page.rstrip().endswith(b"</html>")
            assert "default-src 'none'" in reply.getheader("Content-Security-Policy")
            print("PASS: phone remote serves its page")

            key = open(os.path.join(runtime, "phone.key")).read()
            assert len(key) == 16 and os.stat(os.path.join(runtime, "phone.key")).st_mode & 0o77 == 0
            assert key.encode() not in page
            for bad in (None, "0" * 16, key[:15], key + "0"):
                for method, path in (("GET", "/api/status"), ("POST", "/api/cmd?op=volume&v=1"), ("POST", "/api/play?id=x")):
                    assert call(method, path, bad)[0] == 401, (bad, path)
            state = data("GET", "/api/status", key)
            assert state["state"] == "stopped" and state["vol"] == 100
            print("PASS: phone remote refuses every command without the QR key")

            data("POST", "/api/cmd?op=volume&v=35", key)
            data("POST", "/api/cmd?op=shuffle&v=1", key)
            data("POST", "/api/cmd?op=repeat&v=2", key)
            state = data("GET", "/api/status", key)
            assert (state["vol"], state["shuffle"], state["repeat"]) == (35, 1, 2)
            assert call("POST", "/api/cmd?op=repeat&v=9", key)[0] == 409
            assert call("POST", "/api/cmd?op=reboot", key)[0] == 400
            assert call("GET", "/api/cmd?op=volume&v=1", key)[0] == 404
            print("PASS: phone volume, shuffle and repeat reach the player")

            first = data("GET", "/api/browse?kind=folders&page=0", key)
            last = data("GET", "/api/browse?kind=folders&page=6", key)
            assert first["total"] == 406 and len(first["items"]) == 60 and first["more"] == 1
            assert len(last["items"]) == 46 and last["more"] == 0
            found = data("GET", "/api/browse?kind=folders&f=XZIB", key)
            assert [i["t"] for i in found["items"]] == ["Xzibit"]
            songs = data("GET", "/api/browse?kind=folders&q=" + quote("Xzibit/Restless"), key)
            track = songs["items"][0]
            assert track["t"] == "Test Song" and track["id"]
            data("POST", "/api/play?kind=folders&q=" + quote("Xzibit/Restless") + "&id=" + track["id"], key)
            assert data("GET", "/api/status", key)["queue"] == 1
            assert call("POST", "/api/play?kind=folders&q=Xzibit&id=nope", key)[0] == 409
            assert os.stat(config).st_mode & 0o77 == 0, "music.conf was left readable by others"
            print("PASS: phone browses, searches and plays from SMB folders")

            for path in ("/api/browse?kind=folders&q=../x", "/api/browse?kind=folders&q=%2e%2e%2fx"):
                assert call("GET", path, key)[0] == 502
            for path in ("/api/art/../../phone.key", "/phone.key", "/../phone.key", "/api/art/%2e%2e", "/api/art/" + "0" * 16, "/api/cover"):
                assert call("GET", path, key)[0] == 404, path
            print("PASS: phone remote cannot read other files")

            idle = [socket.create_connection(("127.0.0.1", PHONE)) for _ in range(8)]
            idle[0].sendall(b"GET /api/sta")
            idle[1].sendall(b"\0\xff\r\n\r\n")
            started = time.monotonic()
            data("GET", "/api/status", key)
            assert time.monotonic() - started < 1.0, "an idle phone connection blocked the page"
            flood = socket.create_connection(("127.0.0.1", PHONE))
            try:
                flood.sendall(b"A" * 20000)
            except OSError:
                pass
            data("GET", "/api/status", key)
            for s in idle + [flood]:
                s.close()
            print("PASS: idle and malformed phone connections do not block others")

            info = os.path.join(runtime, "art", "phone.txt")
            deadline = time.monotonic() + 3
            while not os.path.exists(info) and time.monotonic() < deadline:
                time.sleep(.05)
            address, picture = open(info).read().split("\n")[:2]
            assert address.endswith(":%d" % PHONE)
            assert qr_text(picture) == f"{address}/#{key}"
            print("PASS: QR picture decodes to the phone address with valid error correction")

            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=8) == 0
            assert not os.path.exists(info)
            print("PASS: phone remote stops cleanly and withdraws its QR code")
        finally:
            if proc.poll() is None:
                proc.kill()


if __name__ == "__main__":
    main()
