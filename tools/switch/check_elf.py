#!/usr/bin/env python3
"""The Switch program's check before it becomes an NRO (cmake/Switch.cmake's ttyd_nro).

    check_elf.py --readelf <llvm-readelf or aarch64-none-elf-readelf> <program.elf>

libnx's start-up code (nx/source/runtime/dynamic.c) relocates the program itself, and handles only
R_AARCH64_RELATIVE (and NONE): any other dynamic relocation aborts the program before any of its code has run,
with no log and nothing on screen. This lists the program's dynamic relocations by type and fails, naming the
symbols, when there is another kind. It also prints the program's segments: what hbloader has to map, and the
.bss it has to find memory for."""
import argparse
import collections
import re
import subprocess
import sys

ALLOWED = {"R_AARCH64_RELATIVE", "R_AARCH64_NONE"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--readelf", required=True)
    ap.add_argument("elf")
    args = ap.parse_args()

    segs = subprocess.run([args.readelf, "-lW", args.elf], check=True, capture_output=True, text=True).stdout
    print("check_elf.py: segments")
    total_file = total_mem = 0
    for line in segs.splitlines():
        parts = line.split()
        if parts and parts[0] in ("LOAD", "TLS", "DYNAMIC", "GNU_RELRO", "GNU_EH_FRAME"):
            print("  " + " ".join(parts))
            if parts[0] == "LOAD":
                total_file += int(parts[4], 16)
                total_mem += int(parts[5], 16)
    print(f"check_elf.py: loaded {total_file / 2**20:.1f} MiB from the file, {total_mem / 2**20:.1f} MiB in memory "
          f"(.bss and the like {(total_mem - total_file) / 2**20:.1f} MiB)")

    relocs = subprocess.run([args.readelf, "-rW", args.elf], check=True, capture_output=True, text=True).stdout
    kinds = collections.Counter()
    bad = []
    section = ""
    for line in relocs.splitlines():
        m = re.match(r"Relocation section '([^']+)'", line)
        if m:
            section = m.group(1)
            continue
        parts = line.split()
        if len(parts) >= 3 and parts[2].startswith("R_AARCH64_"):
            kinds[parts[2]] += 1
            if parts[2] not in ALLOWED:
                symbol = " ".join(parts[4:]) if len(parts) > 4 else ""
                bad.append(f"  {section} {parts[0]} {parts[2]} {symbol}")
    print("check_elf.py: dynamic relocations: " + (", ".join(f"{k} {v}" for k, v in sorted(kinds.items())) or "none"))
    if bad:
        print(f"check_elf.py: {len(bad)} relocations libnx can't apply at start-up (it would abort before main):")
        for line in bad[:80]:
            print(line)
        sys.exit(1)


if __name__ == "__main__":
    main()
