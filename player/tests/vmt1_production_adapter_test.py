#!/usr/bin/env python3
"""Launch the actual host music daemon and run the production C++ card client."""
import os
import signal
import socket
import struct
import subprocess
import sys
import threading
import tempfile
import time
import wave
from pathlib import Path


def make_wav(path, hz):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    frames = bytearray()
    for i in range(48_000 * 5):
        sample = int(7000 * ((i * hz // 48_000) % 2 * 2 - 1))
        frames += struct.pack("<hh", sample, sample)
    with wave.open(path, "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(2)
        wav.setframerate(48_000)
        wav.writeframes(frames)


def authenticated_relay(root, stop):
    key_path = os.path.join(root, "music-relay", "control.key")
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and not os.path.exists(key_path):
        time.sleep(0.01)
    with open(key_path, "rb") as key_file:
        key = key_file.read()
    if len(key) != 64:
        raise AssertionError("daemon did not provision the expected relay key")
    with socket.create_connection(("127.0.0.1", 29146), timeout=2) as peer:
        peer.settimeout(0.25)
        peer.sendall(b"@\x02" + key)
        if peer.recv(2) != b"OK":
            raise AssertionError("authenticated PCM relay handshake failed")
        while not stop.is_set():
            try:
                if not peer.recv(4096):
                    break
            except TimeoutError:
                continue


def main():
    daemon = os.path.abspath(sys.argv[1])
    client = os.path.abspath(sys.argv[2])
    with tempfile.TemporaryDirectory(prefix="vintendo-vmt1-adapter-") as tmp:
        library = os.path.join(tmp, "library")
        make_wav(os.path.join(library, "01 - Adapter Track A.wav"), 440)
        make_wav(os.path.join(library, "02 - Adapter Track B.wav"), 660)
        runtime = os.path.join(tmp, "runtime")
        proc = subprocess.Popen(
            [daemon, "--library-root", library, "--test-root", runtime,
             "--ipc-port", "9132", "--relay-port", "29146"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            ready = False
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise AssertionError(f"musicd exited before readiness: {proc.stderr.read()}")
                try:
                    with open(os.path.join(tmp, "runtime", "musicd.log"), encoding="utf-8") as log:
                        ready = "ipc=9132" in log.read()
                except OSError:
                    pass
                if ready:
                    break
                time.sleep(0.025)
            if not ready:
                raise AssertionError("actual musicd did not report its VMT1 listener ready")
            deadline=time.monotonic()+5
            while time.monotonic()<deadline:
                try:
                    with open(os.path.join(tmp,"runtime","musicd.log"),encoding="utf-8") as log:
                        if "library local/USB scan complete tracks=2" in log.read():break
                except OSError:pass
                time.sleep(.025)
            else:raise AssertionError("actual musicd did not finish its local fixture scan")
            relay_stop = threading.Event()
            relay_errors = []
            def relay_runner():
                try:
                    authenticated_relay(runtime, relay_stop)
                except Exception as error:
                    relay_errors.append(error)
            relay_thread = threading.Thread(target=relay_runner, daemon=True)
            relay_thread.start()
            time.sleep(0.1)
            run = subprocess.run([client], capture_output=True, text=True, timeout=8)
            sys.stdout.write(run.stdout)
            if run.returncode:
                raise AssertionError(f"production adapter failed ({run.returncode}): {run.stderr}")
            client_diag = run.stderr
            for marker in ("VMT1 client result=ok", "socket_rc=", "connect_rc=0",
                           "stage=recv_payload", "sent=336", "recv="):
                if marker not in client_diag:
                    raise AssertionError(f"production VMT1 client diagnostic missing {marker!r}: {client_diag}")
            relay_stop.set()
            relay_thread.join(timeout=2)
            if relay_errors:
                raise AssertionError(f"PCM relay peer failed: {relay_errors[0]}")
            proc.send_signal(signal.SIGTERM)
            if proc.wait(timeout=5) != 0:
                raise AssertionError("musicd did not exit cleanly")
            log = open(os.path.join(tmp, "runtime", "musicd.log"), encoding="utf-8").read()
            if "Vintendo Music stopped cleanly" not in log:
                raise AssertionError("musicd shutdown was not confirmed")
            if "VMT1 server result=ok op=1" not in log or "stage=dispatch" not in log:
                raise AssertionError("actual musicd did not log VMT1 Status receipt/dispatch")
            if "VMT1 server result=ok op=1" not in log or "stage=send_payload" not in log:
                raise AssertionError("actual musicd did not log VMT1 Status response transmission")
            if "control.key" in client_diag or "control.key" in log:
                raise AssertionError("VMT1 diagnostics unexpectedly mentioned credential path")
            print("PASS: actual musicd and production Music card client; VMT1 client socket/connect/byte trace and daemon request-dispatch/response trace; live status, browse, PlayTrack, playback, Pause, clean shutdown")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stdout:
                proc.stdout.close()
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
