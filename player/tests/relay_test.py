#!/usr/bin/env python3
"""Exercise the actual Music daemon server with the production relay wire helpers."""
import os
import re
import signal
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

MAGIC = 0x31544D56
HEADER = struct.Struct("<IHHHHII")
REQUEST = struct.Struct("<IIIQ40s256s")
STATUS = 1
PLAY = 2


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def exchange(port, operation, request_id):
    payload = REQUEST.pack(0, 0, 0, 0, bytes(40), bytes(256))
    header = HEADER.pack(MAGIC, 4, 1, operation, 0, request_id, len(payload))
    with socket.create_connection(("127.0.0.1", port), timeout=1) as sock:
        sock.sendall(header + payload)
        response = bytearray()
        while len(response) < HEADER.size:
            data = sock.recv(HEADER.size - len(response))
            if not data:
                raise RuntimeError("service closed before VMT1 response header")
            response.extend(data)
        magic, version, kind, echoed_op, _, echoed_id, size = HEADER.unpack(response)
        assert (magic, version, kind, echoed_op, echoed_id) == (MAGIC, 4, 2, operation, request_id)
        body = bytearray()
        while len(body) < size:
            data = sock.recv(size - len(body))
            if not data:
                raise RuntimeError("service closed before VMT1 response body")
            body.extend(data)
        return bytes(body)


def status(port, request_id):
    body = exchange(port, STATUS, request_id)
    assert len(body) >= 36, f"unexpected VMT1 status size {len(body)}"
    return body[0], struct.unpack_from("<Q", body, 28)[0]


def wait_for_line(stream, prefix, deadline):
    # The client flushes each stage marker. readline is safe after select-free polling
    # because the relay-client emits a marker at each wait boundary.
    while time.monotonic() < deadline:
        ready, _, _ = select.select([stream], [], [], min(0.1, deadline - time.monotonic()))
        if not ready:
            continue
        line = stream.readline()
        if not line:
            return ""
        decoded = line.decode("utf-8", "replace").strip()
        print(decoded, flush=True)
        if decoded.startswith(prefix):
            return decoded
    return ""


def main():
    if len(sys.argv) != 4:
        raise SystemExit("usage: relay_test.py <musicd-host> <relay-client> <track.wav>")
    daemon, client, track = map(os.path.abspath, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="vintendo-music-relay-") as temp:
        root = os.path.join(temp, "runtime")
        os.mkdir(root, 0o700)
        relay_port, ipc_port = free_port(), free_port()
        while relay_port == ipc_port:
            ipc_port = free_port()
        proc = subprocess.Popen(
            [daemon, track, "--test-root", root, "--relay-port", str(relay_port), "--ipc-port", str(ipc_port)],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        )
        client_proc = None
        try:
            deadline = time.monotonic() + 5
            initial = None
            while time.monotonic() < deadline:
                try:
                    initial = exchange(ipc_port,STATUS,1)
                    if struct.unpack_from("<I",initial,16)[0]>0:break
                    time.sleep(.02)
                except OSError:
                    if proc.poll() is not None:
                        raise RuntimeError(f"daemon exited early: {proc.stderr.read().decode(errors='replace')}")
                    time.sleep(0.05)
            else:
                raise RuntimeError("daemon did not expose a completed local-library status")
            state = initial[0]
            assert state == 1, f"expected initial Stopped state, got {state}"
            key_path = os.path.join(root, "music-relay", "control.key")
            key = open(key_path, "rb").read()
            assert len(key) == 64 and re.fullmatch(rb"[0-9a-f]{64}", key), "key must be 64 lowercase hex bytes"
            assert os.stat(key_path).st_mode & 0o077 == 0, "key exposes group/other permissions"
            print(f"PASS: key provisioned in Vintendo runtime namespace; size=64; mode={oct(os.stat(key_path).st_mode & 0o777)}")

            client_proc = subprocess.Popen(
                [client, str(relay_port), key_path, "150"], stdout=subprocess.PIPE, stderr=subprocess.PIPE
            )
            first = wait_for_line(client_proc.stdout, "PASS: invalid key rejected", time.monotonic() + 3)
            assert first, "client did not verify invalid-key rejection"
            auth1 = wait_for_line(client_proc.stdout, "PASS: session 1 authenticated", time.monotonic() + 3)
            assert auth1, "valid session 1 did not authenticate"
            result = exchange(ipc_port, PLAY, 2)
            assert len(result) >= 4 and struct.unpack_from("<i", result)[0] == 0, "VMT1 Play was not accepted"

            saw_playing = False
            positions = []
            last_revision = 3
            client_lines = []
            reconnect_at = None
            end_deadline = time.monotonic() + 9
            while time.monotonic() < end_deadline and client_proc.poll() is None:
                state, position = status(ipc_port, last_revision)
                last_revision += 1
                positions.append(position)
                saw_playing |= state == 3
                if state == 3 and reconnect_at is None and len(positions) > 4:
                    # The client announces the disconnection/re-auth; position should
                    # continue afterward, proving playback resumed rather than restarting.
                    pass
                # Drain client output without blocking on a line that has not arrived.
                ready, _, _ = select.select([client_proc.stdout], [], [], 0)
                if ready:
                    line = client_proc.stdout.readline().decode("utf-8", "replace").strip()
                    if line:
                        client_lines.append(line)
                        print(line, flush=True)
                        if line.startswith("PASS: session 2 authenticated"):
                            reconnect_at = position
                time.sleep(0.04)
            rc = client_proc.wait(timeout=1)
            remaining = client_proc.stdout.read().decode("utf-8", "replace").splitlines()
            for line in remaining:
                print(line, flush=True)
                client_lines.append(line)
            assert rc == 0, f"relay client failed: {client_proc.stderr.read().decode(errors='replace')}"
            assert saw_playing, "VMT1 never reported Playing"
            assert reconnect_at is not None, "authenticated reconnect was not observed"
            assert any(p > reconnect_at for p in positions), "playback position did not progress after reconnect"
            assert any("PCM frames=" in line and "session 1" in line for line in client_lines), "no PCM before disconnect"
            assert any("PCM frames=" in line and "session 2" in line for line in client_lines), "no PCM after reconnect"
            assert any("control stop received" in line for line in client_lines), "worker did not receive playback stop"

            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                state, final_pos = status(ipc_port, last_revision)
                last_revision += 1
                if state == 1:
                    break
                time.sleep(0.05)
            assert state == 1 and final_pos >= 2950, f"playback did not complete: state={state}, position={final_pos}"
            assert open(key_path, "rb").read() == key, "reconnect changed or replaced the key"
            print(f"PASS: VMT1 playback progression continued across disconnect/reconnect; final_position_ms={final_pos}")

            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=5) == 0, "daemon did not shut down cleanly"
            log = open(os.path.join(root, "musicd.log"), "r", encoding="utf-8").read()
            assert log.count("authenticated ShellUI audio worker connected") == 2, "server did not record both authenticated sessions"
            assert "Vintendo Music stopped cleanly" in log, "clean shutdown evidence missing"
            assert key.decode() not in log, "authentication key leaked into logs"
            # Service restart keeps the established credential; it must never
            # replace an existing key just because the daemon was relaunched.
            second = subprocess.Popen(
                [daemon, track, "--test-root", root, "--relay-port", str(relay_port), "--ipc-port", str(ipc_port)],
                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
            )
            try:
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    try:
                        status(ipc_port, 99)
                        break
                    except OSError:
                        if second.poll() is not None:
                            raise RuntimeError(f"relaunch failed: {second.stderr.read().decode(errors='replace')}")
                        time.sleep(0.05)
                else:
                    raise RuntimeError("restarted daemon did not become ready")
                assert open(key_path, "rb").read() == key, "service restart overwrote the established credential"
            finally:
                if second.poll() is None:
                    second.send_signal(signal.SIGTERM)
                    assert second.wait(timeout=5) == 0, "restarted daemon did not shut down cleanly"
                if second.stderr:
                    second.stderr.close()
            print("PASS: authenticated disconnect/reconnect, PCM frames, bounded VMT1 progression, SIGTERM cleanup, and no key logging")
            print("PASS: service relaunch preserves existing key and releases its exclusive service lock")
        finally:
            if client_proc and client_proc.poll() is None:
                client_proc.kill(); client_proc.wait(timeout=3)
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill(); proc.wait(timeout=3)
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
