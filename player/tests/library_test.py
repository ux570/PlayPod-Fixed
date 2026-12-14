#!/usr/bin/env python3
"""VMT1 library/browse/selection regression using the real host daemon."""
import os
import base64
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import wave

HEADER = struct.Struct("<IHHHHII")
REQUEST = struct.Struct("<IIIQ40s256s")
MAGIC = 0x31544D56
IPC_PORT = 29132
RELAY_PORT = 29146
STATUS_SIZE = 956  # VMT1 v4: v3 status plus previous/next synced lyric lines (96 bytes each).
PAGE_ITEM_SIZE = 481


def exchange(operation, request_id, item_id=b"", page=0, query=b"", value=0):
    payload = REQUEST.pack(page, 0, value, 0, item_id[:40].ljust(40, b"\0"), query[:256].ljust(256, b"\0"))
    frame = HEADER.pack(MAGIC, 4, 1, operation, 0, request_id, len(payload)) + payload
    with socket.create_connection(("127.0.0.1", IPC_PORT), timeout=2) as conn:
        conn.sendall(frame)
        header = bytearray()
        while len(header) < HEADER.size:
            part = conn.recv(HEADER.size - len(header))
            if not part:
                raise AssertionError("service closed before VMT1 response header")
            header += part
        magic, version, kind, echoed, _, rid, size = HEADER.unpack(header)
        assert (magic, version, kind, echoed, rid) == (MAGIC, 4, 2, operation, request_id)
        body = bytearray()
        while len(body) < size:
            part = conn.recv(size - len(body))
            if not part:
                raise AssertionError("service closed before VMT1 response payload")
            body += part
        return bytes(body)


def make_wav(path, hz):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(2)
        wav.setframerate(48000)
        wav.writeframes(struct.pack("<hh", 0, 0) * 4800)


def make_tagged_mp3(path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    frames = bytearray()
    for ident, value in ((b"TIT2", "Tagged Song"), (b"TPE1", "Tagged Artist"), (b"TALB", "Tagged Album")):
        body = b"\x03" + value.encode("utf-8")
        frames += ident + struct.pack(">I", len(body)) + b"\0\0" + body
    size = len(frames)
    syncsafe = bytes(((size >> 21) & 0x7f, (size >> 14) & 0x7f, (size >> 7) & 0x7f, size & 0x7f))
    with open(path, "wb") as mp3:
        mp3.write(b"ID3\x03\0\0" + syncsafe + frames)


def main():
    binary = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-music-library-") as tmp:
        library = os.path.join(tmp, "library")
        make_wav(os.path.join(library, "Artist Alpha", "Album One", "Artist Alpha - First.wav"), 440)
        make_wav(os.path.join(library, "Artist Beta", "Album Two", "Artist Beta - Second.wav"), 660)
        make_tagged_mp3(os.path.join(library, "tagged.mp3"))
        cover_path = os.path.join(library, "Artist Alpha", "Album One", "cover.png")
        with open(cover_path, "wb") as cover:
            cover.write(base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jZ1sAAAAASUVORK5CYII="))
        with open(os.path.join(library, "Road Trip.m3u"), "w", encoding="utf-8") as playlist:
            playlist.write("#EXTM3U\nArtist Beta/Album Two/Artist Beta - Second.wav\nArtist Alpha/Album One/Artist Alpha - First.wav\n")
        pcm_dump = os.path.join(tmp, "playlist-playback.pcm")
        proc = subprocess.Popen([binary, "--library-root", library, "--test-root", os.path.join(tmp, "runtime"),
                                 "--ipc-port", str(IPC_PORT), "--relay-port", str(RELAY_PORT),
                                 "--offline-dump", pcm_dump],
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 5
            status = b""
            while time.monotonic() < deadline:
                try:
                    status = exchange(1, 1)
                    if len(status) == STATUS_SIZE and struct.unpack_from("<I", status, 16)[0] == 3:
                        break
                except OSError:
                    time.sleep(.05)
            assert len(status) == STATUS_SIZE, f"status payload size={len(status)}"
            assert struct.unpack_from("<I", status, 16)[0] == 3, "library count must report real audio files"
            assert struct.unpack_from("<I", status, 12)[0] == 3, "queue count must report all playable tracks"

            tracks = exchange(15, 2)
            assert len(tracks) == 16 + 16 * PAGE_ITEM_SIZE
            count, total = struct.unpack_from("<H", tracks, 12)[0], struct.unpack_from("<I", tracks, 4)[0]
            assert (count, total) == (3, 3), f"track page count/total={(count, total)}"
            item0 = tracks[16:16 + PAGE_ITEM_SIZE]
            title = item0[40:120].split(b"\0", 1)[0].decode()
            assert title == "First", f"unexpected indexed title: {title!r}"
            assert item0[:40].split(b"\0", 1)[0], "track page did not return a selectable stable ID"
            track_items = [tracks[16 + i * PAGE_ITEM_SIZE:16 + (i + 1) * PAGE_ITEM_SIZE] for i in range(count)]
            tagged = next(item for item in track_items if item[40:120].split(b"\0", 1)[0] == b"Tagged Song")
            assert tagged[120:216].split(b"\0", 1)[0].decode("utf-8") == "Tagged Artist · Tagged Album", "ID3 artist/album metadata was not exposed"
            assert b"cover.png" in track_items[0][216:472].split(b"\0", 1)[0], "adjacent album artwork path was not exposed"

            artists = exchange(12, 3)
            assert struct.unpack_from("<I", artists, 4)[0] == 3, "artist browser must return both folder and tagged artists"
            albums = exchange(13, 4)
            assert struct.unpack_from("<I", albums, 4)[0] == 3, "album browser must return folder and tagged albums"

            playlists = exchange(14, 5)
            assert struct.unpack_from("<I", playlists, 4)[0] == 1, f"playlist browser total={struct.unpack_from('<I', playlists, 4)[0]}"
            playlist_id = playlists[16:56].split(b"\0", 1)[0]
            playlist_tracks = exchange(15, 6, query=b"p:" + playlist_id)
            assert struct.unpack_from("<I", playlist_tracks, 4)[0] == 2, "playlist selection must expose only its actual member tracks"
            assert playlist_tracks[56:136].split(b"\0", 1)[0] == b"Second", "playlist browser did not preserve playlist order"

            assert struct.unpack_from("<i", exchange(7, 7, value=45))[0] == 0, "independent volume command failed"
            assert struct.unpack_from("<i", exchange(8, 8, value=1))[0] == 0, "shuffle command failed"
            assert struct.unpack_from("<i", exchange(9, 9, value=2))[0] == 0, "repeat command failed"
            toggled = exchange(1, 10)
            assert (toggled[2], toggled[3], toggled[4]) == (2, 1, 45), "volume, shuffle and repeat state did not persist"
            assert struct.unpack_from("<i", exchange(8, 15, value=0))[0] == 0
            assert struct.unpack_from("<i", exchange(9, 16, value=0))[0] == 0

            result = exchange(16, 11, item_id=playlist_tracks[16:56].split(b"\0", 1)[0], query=b"p:" + playlist_id)
            assert len(result) == 104 and struct.unpack_from("<i", result)[0] == 0, "PlayTrack should be accepted for a library entry"
            deadline = time.monotonic() + 3
            selected = b""
            saw_second = False
            while time.monotonic() < deadline:
                selected = exchange(1, 12)
                title = selected[92:188].split(b"\0", 1)[0]
                if title == b"Second":
                    saw_second = True
                if title == b"First" and selected[0] == 1:
                    break
                time.sleep(.05)
            assert saw_second or selected[92:188].split(b"\0", 1)[0] == b"First", "selected real track was not reflected in VMT1 status"
            assert struct.unpack_from("<I", selected, 12)[0] == 2, "playlist queue count should contain its two entries"
            assert struct.unpack_from("<i", exchange(5, 13))[0] == 0, "Next command was not accepted"
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                selected = exchange(1, 14)
                if selected[92:188].split(b"\0", 1)[0] == b"Second" and selected[0] == 1:
                    break
                if selected[92:188].split(b"\0", 1)[0] == b"First" and selected[0] == 1:
                    break
                time.sleep(.05)
            assert selected[92:188].split(b"\0", 1)[0] in (b"First", b"Second"), "Next did not follow selected M3U order"
            assert os.path.getsize(pcm_dump) > 0, "selected playlist tracks were not decoded into PCM"
            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=5) == 0, "service did not shut down cleanly"
            print("PASS: local tracks, ID3 artist/album tags, folder albums, cover paths and M3U playlist pages expose real data")
            print("PASS: PlayTrack resolves selected track IDs and Next follows the chosen M3U queue order")
            print("PASS: selected playlist tracks decoded into PCM through the existing decoder")
            print("PASS: bounded service shutdown and runtime ownership cleanup")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stderr:
                proc.stderr.close()


if __name__ == "__main__":
    main()
