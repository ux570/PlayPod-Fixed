#!/usr/bin/env python3
"""make_bundle.py OUTPUT_FOLDER PS5_PATH=FILE...: lists files for playpod.elf to carry."""
from pathlib import Path
import sys

out = Path(sys.argv[1])
assembly, header, rows = ["    .section .rodata"], [], []
for i, pair in enumerate(sys.argv[2:]):
    target, source = pair.split("=", 1)
    assembly += ["    .balign 16", f"    .globl file_{i}, file_{i}_end", f"file_{i}:",
                 f'    .incbin "{Path(source).resolve()}"', f"file_{i}_end:"]
    header.append(f"extern const unsigned char file_{i}[], file_{i}_end[];")
    rows.append(f'    {{"{target}", file_{i}, file_{i}_end}},')
(out / "bundle.S").write_text("\n".join(assembly) + '\n    .section .note.GNU-stack,"",@progbits\n')
(out / "bundle.h").write_text("#pragma once\n" + "\n".join(header) +
    "\nstruct bundled_file { const char *path; const unsigned char *data, *end; };\n"
    "static const struct bundled_file bundle[] = {\n" + "\n".join(rows) +
    "\n};\nstatic const unsigned long bundle_count = sizeof bundle / sizeof *bundle;\n")
