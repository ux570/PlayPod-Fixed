#!/usr/bin/env python3
"""Fail packaging if a daemon thread entry in the PS5 ELF has an oversized stack frame.

Host fixtures run with glibc's 8 MiB default thread stack and compile the network
lyrics path out (VINTENDO_MUSIC_OFFLINE), so they cannot reveal a thread-stack
overflow. Candidates f57d..1445 all vanished on console right after
"thread_start name=lyrics": lyrics_main reserved a 0x11a48 (72 KiB) frame.
This check reads the Prospero ELF itself.
"""
import re
import subprocess
import sys
from pathlib import Path

THREADS = ("player_main", "library_main", "vmt_server_main", "lyrics_main", "phone_main")
LIMIT = 32 * 1024
OBJDUMP = "llvm-objdump-18"
NM = "llvm-nm-18"


def main() -> None:
    elf = Path(sys.argv[1]) / "vintendo-musicd.elf"
    symbols = subprocess.run([NM, "-C", str(elf)], check=True, capture_output=True, text=True).stdout
    if " U pthread_attr_setstacksize" not in symbols:
        raise SystemExit("FAIL: vintendo-musicd.elf does not set explicit thread stack sizes")
    failures = []
    for name in THREADS:
        match = re.search(rf"^([0-9a-f]+) t .*::{name}\(void\*\)$", symbols, re.M)
        if not match:
            raise SystemExit(f"FAIL: thread entry {name} not found in symbols")
        start = int(match.group(1), 16)
        dump = subprocess.run([OBJDUMP, "-d", "--no-show-raw-insn", f"--start-address={start:#x}",
                               f"--stop-address={start + 0x40:#x}", str(elf)],
                              check=True, capture_output=True, text=True).stdout
        sub = re.search(r"subq\s+\$0x([0-9a-f]+), %rsp", dump)
        frame = int(sub.group(1), 16) if sub else 0
        print(f"{name}: frame {frame} bytes")
        if frame > LIMIT:
            failures.append(f"{name} frame {frame} > {LIMIT}")
    if failures:
        raise SystemExit("FAIL: oversized thread frames: " + "; ".join(failures))
    print(f"PASS: all {len(THREADS)} daemon thread frames <= {LIMIT} bytes; explicit stack size imported")


if __name__ == "__main__":
    main()
