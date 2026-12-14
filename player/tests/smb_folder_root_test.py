#!/usr/bin/env python3
"""Prove the production daemon starts SMB browsing at the share root."""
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
MAGIC = 0x31544D56
IPC_PORT = 29172
RELAY_PORT = 29173
ITEM_SIZE = 481
PAGE_SIZE = 16 + 16 * ITEM_SIZE


def exchange(operation, request_id, query=b"", item_id=b"", item_index=0):
    payload = REQUEST.pack(0, item_index, 0, 0, item_id[:40].ljust(40, b"\0"), query[:256].ljust(256, b"\0"))
    frame = HEADER.pack(MAGIC, 4, 1, operation, 0, request_id, len(payload)) + payload
    with socket.create_connection(("127.0.0.1", IPC_PORT), timeout=2) as conn:
        conn.sendall(frame)
        data = bytearray()
        while len(data) < HEADER.size:
            part = conn.recv(HEADER.size - len(data))
            if not part:
                raise AssertionError("daemon closed before response header")
            data.extend(part)
        magic, version, kind, op, _, rid, size = HEADER.unpack(data)
        assert (magic, version, kind, op, rid) == (MAGIC, 4, 2, operation, request_id)
        body = bytearray()
        while len(body) < size:
            part = conn.recv(size - len(body))
            if not part:
                raise AssertionError("daemon closed before response body")
            body.extend(part)
        assert size == (104 if operation == 16 else PAGE_SIZE)
        return bytes(body)


def items(page):
    count, total = struct.unpack_from("<HI", page, 12)[0], struct.unpack_from("<I", page, 4)[0]
    result = []
    for index in range(count):
        item = page[16 + index * ITEM_SIZE:16 + (index + 1) * ITEM_SIZE]
        title = item[40:120].split(b"\0", 1)[0].decode()
        result.append((title, item[480]))
    return total, result


def main():
    binary = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-smb-folders-") as root:
        runtime = os.path.join(root, "runtime")
        config = os.path.join(root, "music.conf")
        # This legacy value caused the user-visible bug: it starts inside one
        # album and hides all sibling folders. New Vintendo builds ignore it.
        with open(config, "w", encoding="utf-8") as stream:
            stream.write("smb=1\nserver=localhost\nshare=music\nsmb_root=Xzibit/Restless\n")
        os.chmod(config, 0o600)
        env = dict(os.environ, VUI_SMB_FIXTURE="1")
        proc = subprocess.Popen([binary, "--test-root", runtime, "--config", config,
                                 "--ipc-port", str(IPC_PORT), "--relay-port", str(RELAY_PORT)],
                                env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 5
            root_page = None
            while time.monotonic() < deadline:
                try:
                    root_page = exchange(17, 1)
                    break
                except OSError:
                    time.sleep(.05)
            assert root_page is not None, "daemon did not start SMB fixture"
            total, root_items = items(root_page)
            assert total == 2, f"share root should expose 2 folders, got {total}: {root_items}"
            assert {name for name, kind in root_items if kind == 1} == {"Live Sets", "Xzibit"}

            xzibit_page = exchange(17, 2, b"Xzibit")
            total, albums = items(xzibit_page)
            assert total == 2, f"Xzibit should expose both sibling folders, got {total}: {albums}"
            assert {name for name, kind in albums if kind == 1} == {"Albums", "Restless"}

            track_page = exchange(17, 3, b"Xzibit/Restless")
            total, tracks = items(track_page)
            assert total == 1 and tracks == [("Test Song", 0)], f"selected folder did not show its real track row: {tracks}"
            track_id=track_page[16:56].split(b"\0",1)[0]
            result=exchange(16,4,item_id=track_id,item_index=1)
            assert struct.unpack_from("<i",result)[0]==0,"selected SMB track ID did not queue for playback"
            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=5) == 0, "daemon did not shut down cleanly"
            print("PASS: legacy smb_root=Xzibit/Restless no longer hides share-root folders")
            print("PASS: folder navigation lists sibling albums, then the selected folder's track")
            print("PASS: selecting an SMB track resolves its stable ID and queues the folder tracks")
            print("PASS: VMT1 BrowseFolders pages contain actual selectable folder/track entries")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
