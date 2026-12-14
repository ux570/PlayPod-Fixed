#!/usr/bin/env python3
import math
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import wave

MAGIC = 0x31544D56
HEADER = struct.Struct("<IHHHHII")
REQUEST = struct.Struct("<IIIQ40s256s")
PORT = 9132
LYRIC_LINE, LYRIC_PREVIOUS, LYRIC_NEXT = (636, 128), (764, 96), (860, 96)
STATUS_SIZE = 956


def text(status, field):
    offset, size = field
    return status[offset:offset + size].split(b"\0", 1)[0].decode("utf-8", "replace")


def exchange(operation, request_id):
    payload = REQUEST.pack(0, 0, 0, 0, bytes(40), bytes(256))
    # VMT1 v4 Status: the v2 playback fields keep their offsets; v3 appended the
    # current synced lyric line (636) and v4 the previous (764) and next (860).
    header = HEADER.pack(MAGIC, 4, 1, operation, 0, request_id, len(payload))
    with socket.create_connection(("127.0.0.1", PORT), timeout=1.0) as sock:
        sock.sendall(header + payload)
        response = bytearray()
        while len(response) < HEADER.size:
            data = sock.recv(HEADER.size - len(response))
            if not data:
                raise RuntimeError("service closed before response header")
            response.extend(data)
        magic, version, kind, echoed_op, _, echoed_id, size = HEADER.unpack(response)
        assert (magic, version, kind, echoed_op, echoed_id) == (MAGIC, 4, 2, operation, request_id)
        body = bytearray()
        while len(body) < size:
            data = sock.recv(size - len(body))
            if not data:
                raise RuntimeError("service closed before response body")
            body.extend(data)
        return bytes(body)


def make_wave(path, seconds=2.0, rate=44100):
    with wave.open(path, "wb") as out:
        out.setnchannels(2)
        out.setsampwidth(2)
        out.setframerate(rate)
        frames = bytearray()
        for i in range(int(seconds * rate)):
            sample = int(10000 * math.sin(2 * math.pi * 440 * i / rate))
            frames += struct.pack("<hh", sample, sample)
        out.writeframes(frames)


def main():
    if len(sys.argv) not in (2, 4):
        raise SystemExit("usage: offline_test.py /path/to/vintendo-musicd-host [track.wav expected_frames]")
    binary = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-music-offline-") as temp:
        source = os.path.abspath(sys.argv[2]) if len(sys.argv) == 4 else os.path.join(temp, "legal-generated-tone.wav")
        expected_frames = int(sys.argv[3]) if len(sys.argv) == 4 else 96000
        pcm = os.path.join(temp, "decoded-48k-stereo.pcm")
        check_lyrics = len(sys.argv) == 2
        if check_lyrics:
            make_wave(source)
            with open(os.path.splitext(source)[0] + ".lrc", "w", encoding="utf-8") as lrc:
                lrc.write("[00:00.20]First line\n[00:00.80]Second line\n[00:01.40]Third line\n")
        proc = subprocess.Popen([binary, source, "--offline-dump", pcm], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 5
            while True:
                try:
                    status = exchange(1, 1)
                    break
                except OSError:
                    if time.monotonic() >= deadline:
                        raise RuntimeError("VMT1 service did not listen on loopback:9132")
                    time.sleep(0.05)
            assert status[0] == 1, f"initial playback state was {status[0]}, expected Stopped"
            deadline = time.monotonic() + 5
            while struct.unpack_from("<I", status, 16)[0] == 0 and time.monotonic() < deadline:
                time.sleep(0.02)
                status = exchange(1, 11)
            assert struct.unpack_from("<I", status, 16)[0] > 0, "library scan did not publish the positional track"
            result = exchange(2, 2)
            assert len(result) == 104 and struct.unpack_from("<i", result)[0] == 0, "Play command was not acknowledged"
            play_started = time.monotonic()
            saw_playing = False
            lyric_context = None
            final = None
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                fresh = exchange(1, 3)
                assert len(fresh) == STATUS_SIZE, f"status payload size={len(fresh)}"
                state = fresh[0]
                if text(fresh, LYRIC_LINE) == "Second line":
                    lyric_context = (text(fresh, LYRIC_PREVIOUS), text(fresh, LYRIC_NEXT))
                pos = struct.unpack_from("<Q", fresh, 28)[0]
                saw_playing |= state == 3
                if state == 1 and pos >= 1900:
                    final = (state, pos)
                    break
                time.sleep(0.04)
            assert saw_playing, "service never reported Playing"
            if check_lyrics:
                assert lyric_context == ("First line", "Third line"), f"lyric context while on line 2: {lyric_context}"
                print("PASS: VMT1 v4 lyric context: previous/current/next follow the LRC cues")
            assert final and final[1] >= 1900, f"service did not reach track end: {final}"
            elapsed = time.monotonic() - play_started
            expected_seconds = expected_frames / 48000.0
            assert elapsed >= expected_seconds * 0.90, f"track ended too quickly: elapsed={elapsed:.3f}s expected={expected_seconds:.3f}s"
            proc.send_signal(signal.SIGTERM)
            rc = proc.wait(timeout=5)
            assert rc == 0, f"service did not exit cleanly: rc={rc}"
            stderr_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if os.environ.get("VUI_EXPECT_PACER_FALLBACK") == "1":
                assert "clock_nanosleep failed rc=22; using relative monotonic fallback" in stderr_text, f"forced pacer fallback was not observed: {stderr_text}"
            pcm_bytes = os.path.getsize(pcm)
            frame_count = pcm_bytes // 4
            assert pcm_bytes % 4 == 0 and frame_count == expected_frames, f"expected {expected_frames} output frames, got {frame_count}"
            with open(pcm, "rb") as f:
                samples = struct.unpack("<" + "h" * min(frame_count * 2, 8192), f.read(16384))
            peak = max(abs(value) for value in samples)
            assert peak >= 8000, f"decoded signal peak too low: {peak}"
            print(f"PASS: {os.path.basename(source)} decode -> 48 kHz stereo PCM; frames={frame_count}; peak={peak}; paced_elapsed={elapsed:.3f}s")
            print("PASS: VMT1 Status, Play acknowledgement, monotonic progress, end state, SIGTERM cleanup")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
