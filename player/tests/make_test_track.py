#!/usr/bin/env python3
"""Create a short synthetic, original PCM test melody (no third-party audio)."""
import math
import struct
import sys
import wave

RATE = 48000
NOTES = (523.25, 659.25, 783.99, 659.25)
SECONDS_PER_NOTE = 0.75


def main(path):
    frames = bytearray()
    for note_index, frequency in enumerate(NOTES):
        count = int(RATE * SECONDS_PER_NOTE)
        for i in range(count):
            edge = min(i / (RATE * 0.02), (count - i) / (RATE * 0.03), 1.0)
            envelope = max(0.0, min(1.0, edge))
            fundamental = math.sin(2.0 * math.pi * frequency * i / RATE)
            overtone = 0.16 * math.sin(4.0 * math.pi * frequency * i / RATE)
            sample = int(9500 * envelope * (fundamental + overtone))
            frames += struct.pack("<hh", sample, sample)
    with wave.open(path, "wb") as out:
        out.setnchannels(2)
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes(frames)
    print(f"generated {path}: {len(NOTES)*SECONDS_PER_NOTE:.2f}s, {RATE}Hz stereo S16, synthetic original tones")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: make_test_track.py output.wav")
    main(sys.argv[1])
