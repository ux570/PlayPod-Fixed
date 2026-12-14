#!/usr/bin/env python3
"""A stalled PCM hello must not block live Music-card Status responses."""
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
IPC_PORT, RELAY_PORT = 29212, 29213


def status(timeout):
    payload = REQUEST.pack(0, 0, 0, 0, bytes(40), bytes(256))
    frame = HEADER.pack(MAGIC, 4, 1, 1, 0, 77, len(payload)) + payload
    with socket.create_connection(("127.0.0.1", IPC_PORT), timeout=timeout) as conn:
        conn.settimeout(timeout)
        conn.sendall(frame)
        raw = bytearray()
        while len(raw) < HEADER.size:
            raw.extend(conn.recv(HEADER.size - len(raw)))
        _, _, kind, op, _, request_id, size = HEADER.unpack(raw)
        assert (kind, op, request_id) == (2, 1, 77)
        body = bytearray()
        while len(body) < size:
            body.extend(conn.recv(size - len(body)))
        assert size >= 4
        return bytes(body)


def main():
    daemon = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-relay-vmt-isolation-") as temp:
        runtime = os.path.join(temp, "runtime")
        proc = subprocess.Popen(
            [daemon, "--test-root", runtime, "--ipc-port", str(IPC_PORT),
             "--relay-port", str(RELAY_PORT)],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        relay = None
        try:
            deadline = time.monotonic() + 3
            log_path = os.path.join(runtime, "musicd.log")
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise AssertionError(f"daemon exited before ready: {proc.stderr.read()}")
                try:
                    status(0.5)
                    break
                except OSError:
                    time.sleep(0.02)
            else:
                raise AssertionError("VMT1 did not become ready")

            relay = socket.create_connection(("127.0.0.1", RELAY_PORT), timeout=0.5)
            relay.settimeout(0.5)
            time.sleep(0.08)  # allow the relay listener to accept and await its hello
            started = time.monotonic()
            body = status(0.35)
            elapsed = time.monotonic() - started
            assert len(body) >= 4, f"short Status body: {len(body)}"
            assert elapsed < 0.25, f"Status stalled behind PCM hello for {elapsed:.3f}s"
            with open(log_path, encoding="utf-8") as stream:
                log = stream.read()
            assert "thread_start name=vmt1 rc=0" in log
            assert "VMT1 server result=ok op=1 id=77 stage=send_payload" in log
            print(f"PASS: Music Status replied in {elapsed*1000:.1f} ms while relay hello remained incomplete")
            print("PASS: independent VMT1 thread logged a complete request/response during stalled relay handshake")
        finally:
            if relay is not None:
                relay.close()
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
                assert proc.wait(timeout=5) == 0, "daemon failed cooperative shutdown"
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
