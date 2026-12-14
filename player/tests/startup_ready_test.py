#!/usr/bin/env python3
"""The IPC/PCM service must be ready before any SMB connection or library walk."""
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
IPC_PORT, RELAY_PORT = 29192, 29193


def transact(operation):
    payload = REQUEST.pack(0, 0, 0, 0, bytes(40), bytes(256))
    frame = HEADER.pack(MAGIC, 4, 1, operation, 0, 1, len(payload)) + payload
    with socket.create_connection(("127.0.0.1", IPC_PORT), timeout=1) as conn:
        conn.sendall(frame)
        header = conn.recv(HEADER.size)
        if len(header) != HEADER.size:
            raise AssertionError(f"short VMT1 header: {len(header)}")
        _, _, _, _, _, _, size = HEADER.unpack(header)
        body = bytearray()
        while len(body) < size:
            part = conn.recv(size - len(body))
            if not part:
                raise AssertionError("short VMT1 status payload")
            body.extend(part)
        return bytes(body)


def status():
    return transact(1)


def main():
    daemon = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-start-ready-") as temp:
        config = os.path.join(temp, "music.conf")
        with open(config, "w", encoding="utf-8") as stream:
            stream.write("smb=1\nserver=localhost\nshare=music\n")
        os.chmod(config, 0o600)
        env = dict(os.environ, VUI_SMB_FIXTURE="1", VUI_SMB_CONNECT_DELAY_MS="2500")
        proc = subprocess.Popen([daemon, "--config", config, "--test-root", os.path.join(temp, "runtime"),
                                 "--ipc-port", str(IPC_PORT), "--relay-port", str(RELAY_PORT)],
                                env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            started = time.monotonic()
            deadline = started + 2
            response = None
            while time.monotonic() < deadline:
                try:
                    response = status()
                    break
                except OSError:
                    if proc.poll() is not None:
                        raise AssertionError(f"daemon exited before VMT1 readiness: {proc.stderr.read()}")
                    time.sleep(0.02)
            elapsed = time.monotonic() - started
            assert response is not None, "VMT1 did not answer while the configured SMB server was slow"
            assert elapsed < 1.5, f"service startup waited for SMB: {elapsed:.3f}s"
            assert response[0] == 1, f"expected live Stopped state, got {response[0]}"
            with open(os.path.join(temp, "runtime", "musicd.log"), encoding="utf-8") as stream:
                startup_log = stream.read()
            player_ready = startup_log.find("thread_start name=player rc=0")
            library_ready = startup_log.find("thread_start name=library rc=0")
            service_ready = startup_log.find("Vintendo Music authenticated PCM server ready")
            lyrics_start = startup_log.find("thread_start name=lyrics rc=0")
            assert min(player_ready, library_ready, service_ready, lyrics_start) >= 0, \
                f"missing startup checkpoint(s): {startup_log}"
            assert player_ready < library_ready < service_ready < lyrics_start, \
                f"optional lyrics thread started before Music service readiness: {startup_log}"
            assert "SMB mode defers local/USB scan until RefreshLibrary" in startup_log, \
                f"SMB mode did not defer unrelated local/USB indexing: {startup_log}"
            assert "library local/USB scan started" not in startup_log, \
                "SMB startup unexpectedly began local/USB scan"
            print(f"PASS: VMT1 and relay-ready startup precede SMB access ({elapsed*1000:.0f} ms, fixture SMB delay=2500 ms)")
            print("PASS: player and library threads reach readiness before optional lyrics thread")
            transact(11)  # RefreshLibrary remains available as an explicit action.
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline:
                with open(os.path.join(temp, "runtime", "musicd.log"), encoding="utf-8") as stream:
                    startup_log = stream.read()
                if "library local/USB scan complete" in startup_log:
                    break
                time.sleep(0.02)
            else:
                raise AssertionError("explicit RefreshLibrary did not start and finish local/USB indexing")
            print("PASS: SMB startup defers local/USB walk; explicit RefreshLibrary still performs it")
            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=5) == 0, "service did not shut down cleanly"
            print("PASS: cooperative shutdown during deferred local/USB indexing")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
