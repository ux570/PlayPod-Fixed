#!/usr/bin/env python3
"""6000 tracks against the real host daemon: no 4096 cap, quick browse pages, unique ids."""
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time

import library_test as vmt

ARTISTS, PER_ARTIST = 300, 20


def main():
    binary = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="vintendo-music-large-") as tmp:
        library = os.path.join(tmp, "library")
        vmt.make_wav(os.path.join(tmp, "seed.wav"), 440)
        with open(os.path.join(tmp, "seed.wav"), "rb") as seed:
            data = seed.read()[:44]
        for artist in range(ARTISTS):
            folder = os.path.join(library, f"Artist {artist:03d}", f"Album {artist:03d}")
            os.makedirs(folder)
            for number in range(1, PER_ARTIST + 1):
                with open(os.path.join(folder, f"{number:02d} - Song {number}.wav"), "wb") as track:
                    track.write(data)
        total = ARTISTS * PER_ARTIST
        with open(os.path.join(library, "Mix.m3u"), "w", encoding="utf-8") as playlist:
            for artist in range(ARTISTS - 1, -1, -1):
                playlist.write(f"Artist {artist:03d}/Album {artist:03d}/07 - Song 7.wav\n")
        started = time.monotonic()
        proc = subprocess.Popen([binary, "--library-root", library, "--test-root", os.path.join(tmp, "runtime"),
                                 "--ipc-port", str(vmt.IPC_PORT), "--relay-port", str(vmt.RELAY_PORT)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            status = b""
            while time.monotonic() < started + 60:
                try:
                    status = vmt.exchange(1, 1)
                    if len(status) == vmt.STATUS_SIZE and struct.unpack_from("<I", status, 16)[0] == total:
                        break
                except OSError:
                    time.sleep(.05)
            scan = time.monotonic() - started
            count = struct.unpack_from("<I", status, 16)[0]
            assert count == total, f"library count {count}, expected {total}"

            def timed(operation, **kwargs):
                at = time.monotonic()
                page = vmt.exchange(operation, 2, **kwargs)
                return page, (time.monotonic() - at) * 1000

            artists, artists_ms = timed(12)
            assert struct.unpack_from("<I", artists, 4)[0] == ARTISTS, "artist grouping"
            albums, albums_ms = timed(13, page=(ARTISTS - 1) // 15)
            assert struct.unpack_from("<I", albums, 4)[0] == ARTISTS, "album grouping"
            assert struct.unpack_from("<H", albums, 12)[0] == (ARTISTS % 15 or 15), "last album page"
            last, tracks_ms = timed(15, page=(total - 1) // 15)
            assert struct.unpack_from("<I", last, 4)[0] == total
            first = last[16:16 + vmt.PAGE_ITEM_SIZE]
            assert first[40:120].split(b"\0", 1)[0].startswith(b"Song "), "track number stripped from title"
            assert first[120:216].split(b"\0", 1)[0].startswith(b"Artist "), "number prefix must not become the artist"
            ids = set()
            for page in range(0, 40):
                body = vmt.exchange(15, 3, page=page)
                for i in range(struct.unpack_from("<H", body, 12)[0]):
                    ids.add(body[16 + i * vmt.PAGE_ITEM_SIZE:56 + i * vmt.PAGE_ITEM_SIZE])
            assert len(ids) == 600, "track ids must be unique"
            playlists, _ = timed(14)
            playlist_id = playlists[16:56].split(b"\0", 1)[0]
            mix, playlist_ms = timed(15, query=b"p:" + playlist_id)
            assert struct.unpack_from("<I", mix, 4)[0] == ARTISTS, "every playlist member found"
            assert mix[136:232].split(b"\0", 1)[0].startswith(b"Artist 299"), "playlist order kept"
            proc.send_signal(signal.SIGTERM)
            assert proc.wait(timeout=10) == 0
            print(f"PASS: {total} tracks; scan {scan:.2f}s; ms artists={artists_ms:.1f} albums={albums_ms:.1f} "
                  f"last-track-page={tracks_ms:.1f} playlist={playlist_ms:.1f} (host timings)")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)


if __name__ == "__main__":
    main()
