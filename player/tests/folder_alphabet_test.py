#!/usr/bin/env python3
"""Exercise paged SMB folders and VMT1 A-Z jumps against the real host daemon."""
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

HEADER = struct.Struct("<IHHHHII")
REQUEST = struct.Struct("<IIIQ40s256s")
MAGIC, IPC_PORT, RELAY_PORT = 0x31544D56, 29182, 29183
ITEM_SIZE, PAGE_SIZE = 481, 16 + 16 * 481


def exchange(operation, rid, *, page=0, value=0, item_index=0):
    payload = REQUEST.pack(page, item_index, value, 0, b"\0" * 40, b"\0" * 256)
    frame = HEADER.pack(MAGIC, 4, 1, operation, 0, rid, len(payload)) + payload
    with socket.create_connection(("127.0.0.1", IPC_PORT), timeout=3) as conn:
        conn.sendall(frame)
        head = bytearray()
        while len(head) < HEADER.size:
            part = conn.recv(HEADER.size - len(head))
            if not part:
                raise AssertionError("daemon closed before response header")
            head.extend(part)
        magic, version, kind, op, _, response_id, size = HEADER.unpack(head)
        assert (magic, version, kind, op, response_id) == (MAGIC, 4, 2, operation, rid)
        body = bytearray()
        while len(body) < size:
            part = conn.recv(size - len(body))
            if not part:
                raise AssertionError("daemon closed before response payload")
            body.extend(part)
        assert size == PAGE_SIZE
        return bytes(body)


def refresh(rid):
    payload = REQUEST.pack(0, 0, 0, 0, b"\0" * 40, b"\0" * 256)
    with socket.create_connection(("127.0.0.1", IPC_PORT), timeout=3) as conn:
        conn.sendall(HEADER.pack(MAGIC, 4, 1, 11, 0, rid, len(payload)) + payload)
        while conn.recv(4096):
            pass


def page_info(body):
    offset, total = struct.unpack_from("<II", body, 0)
    count, focus = struct.unpack_from("<HH", body, 12)
    titles = []
    for i in range(count):
        item = body[16 + i * ITEM_SIZE:16 + (i + 1) * ITEM_SIZE]
        titles.append(item[40:120].split(b"\0", 1)[0].decode())
    return offset, total, count, focus, titles


def main():
    daemon = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-folder-az-") as root:
        config = os.path.join(root, "music.conf")
        with open(config, "w", encoding="utf-8") as f:
            f.write("smb=1\nserver=localhost\nshare=music\n")
        os.chmod(config, 0o600)
        env = dict(os.environ, VUI_SMB_FIXTURE="1", VUI_SMB_STRESS="1", VUI_SMB_CONNECT_DELAY_MS="400")
        proc = subprocess.Popen([daemon, "--test-root", os.path.join(root, "runtime"),
                                 "--config", config, "--ipc-port", str(IPC_PORT),
                                 "--relay-port", str(RELAY_PORT)], env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 8
            first = None
            while time.monotonic() < deadline:
                try:
                    first = exchange(17, 1)
                    break
                except OSError:
                    time.sleep(.05)
            assert first is not None, "fixture daemon did not become ready"
            offset, total, count, _, titles = page_info(first)
            assert (offset, count) == (0, 15)
            assert total == 406, f"expected 404 synthetic + 2 regular folders, got {total}"
            assert len(titles) == 15

            started = time.monotonic()
            jumped = exchange(17, 2, value=ord("M"))
            offset, total, count, focus, titles = page_info(jumped)
            assert total == 406 and offset % 15 == 0 and count == 15
            assert titles[focus].startswith("M Folder"), (offset, focus, titles)
            jump_target=titles[focus]

            last = exchange(17, 3, page=(total - 1) // 15)
            offset, _, count, _, titles = page_info(last)
            assert offset == 405 and count == 1 and titles[-1].startswith("Z Folder")
            exchange(17, 4)
            assert time.monotonic() - started < .2, "paging re-read a slow share"
            refresh(5)
            started = time.monotonic()
            exchange(17, 6)
            assert time.monotonic() - started >= .4, "refresh kept the old listing"
            print("PASS: a slow share is read once for paging, and again after refresh")
            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=5) == 0, "daemon did not shut down cleanly"
            print("PASS: 406 SMB folders remain reachable across VMT1 pages")
            print(f"PASS: direct M jump lands on {jump_target}; returned focus index={focus}")
            print("PASS: final page is reachable; folder totals are not capped at 16")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
