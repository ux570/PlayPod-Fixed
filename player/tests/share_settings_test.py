#!/usr/bin/env python3
"""Settings on the TV: saving the network share, refusals, and the saved file."""
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

IPC, RELAY = 29382, 29383
SIZE = 4 + 64 + 80 + 80 + 128 + 112
GET, SAVE = 20, 21


def exchange(operation, payload):
    with socket.create_connection(("127.0.0.1", IPC), timeout=5) as sock:
        sock.sendall(struct.pack("<IHHHHII", 0x31544D56, 4, 1, operation, 0, 7, len(payload)) + payload)
        reply = b""
        while len(reply) < 20 + SIZE:
            part = sock.recv(4096)
            assert part, "connection closed"
            reply += part
    assert struct.unpack("<I", reply[16:20])[0] == SIZE
    body = reply[20:]
    text = lambda at, size: body[at:at + size].split(b"\0")[0].decode()
    return {"enabled": body[0], "has_password": body[1], "state": body[3], "host": text(4, 64), "share": text(68, 80),
            "user": text(148, 80), "password": text(228, 128), "message": text(356, 112)}


def save(host, share="music", user="", password="", enabled=1, keep=0):
    fit = lambda value, size: value.encode().ljust(size, b"\0")
    return exchange(SAVE, bytes([enabled, 0, keep, 0]) + fit(host, 64) + fit(share, 80) + fit(user, 80) + fit(password, 128) + bytes(112))


def get():
    return exchange(GET, bytes(20 + 40 + 256))


def settled():
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        found = get()
        if found["state"] != 1:
            return found
        time.sleep(.05)
    raise AssertionError("still connecting")


def run(binary, root, fixture, check):
    config = os.path.join(root, "new", "music.conf")  # neither exists on a fresh install
    env = dict(os.environ)
    env.pop("VUI_SMB_FIXTURE", None)
    if fixture:
        env["VUI_SMB_FIXTURE"] = "1"
    proc = subprocess.Popen([binary, "--test-root", os.path.join(root, "runtime"), "--config", config, "--ipc-port", str(IPC),
                             "--relay-port", str(RELAY), "--phone-port", "29384", "--library-root", root],
                            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 5
        while True:
            try:
                first = get()
                break
            except OSError:
                assert time.monotonic() < deadline, "daemon did not start"
                time.sleep(.05)
        check(first, config)
    finally:
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=10)


def main():
    binary = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="playpod-share-") as root:
        def fresh(first, config):
            assert not first["enabled"] and not first["host"] and not os.path.exists(config)
            for refused in (save(""), save("nas", share=""), save("nas", share="a/b"), save("nas\nsmb=0")):
                assert refused["state"] == 3 and refused["message"], refused
            assert not os.path.exists(config), "a refused change was saved"
            assert save("192.0.2.7", user="me", password="p=w #1")["state"] in (1, 2)
            found = settled()
            assert found["state"] == 2 and ("Found 2" in found["message"] or "找到 2" in found["message"]), found
            assert found["has_password"] and not found["password"], "the password was sent back"
            assert os.stat(config).st_mode & 0o77 == 0
            lines = open(config).read().splitlines()
            assert {"smb=1", "server=", "server_ip=192.0.2.7", "username=me", "password=p=w #1"} <= set(lines), lines
            save("nas", user="me", keep=1)
            assert "password=p=w #1" in open(config).read()
            assert "server=nas" in open(config).read()
        run(binary, root, True, fresh)

        def reopened(first, config):
            assert first["enabled"] and first["host"] == "nas" and first["has_password"]
            save("nas", keep=1)
            found = settled()
            assert found["state"] == 3 and found["message"], found  # nothing answers
            save("nas", enabled=0, keep=1)
            assert settled()["state"] == 0
        run(binary, root, False, reopened)
    print("Share settings passed")


if __name__ == "__main__":
    main()
