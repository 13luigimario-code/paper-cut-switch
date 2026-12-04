#!/usr/bin/env python3
"""The Switch build's list of the program's constructors (port/switch/platform_switch.c logs each by name as it
runs them, so a start-up that dies before main says where).

    ctors.py --readelf <readelf> --nm <nm> <program.elf> <out ctors.txt>

Writes "<offset> <name>" for each entry of .preinit_array then .init_array, in the order they run. An NRO is
linked at 0 and is position independent, so each entry is a relative relocation: its addend is the function's
offset. A file's constructor is usually its _GLOBAL__sub_I_<file> function, local, so every symbol is read."""
import argparse
import bisect
import re
import subprocess
import sys


def run(*cmd):
    return subprocess.run(list(cmd), check=True, capture_output=True, text=True).stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--readelf", required=True)
    ap.add_argument("--nm", required=True)
    ap.add_argument("elf")
    ap.add_argument("out")
    args = ap.parse_args()

    sections = {}
    for line in run(args.readelf, "-SW", args.elf).splitlines():
        m = re.search(r"\]\s+(\S+)\s+\S+\s+([0-9a-fA-F]+)\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)", line)
        if m:
            sections[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16))

    relative = {}
    for line in run(args.readelf, "-rW", args.elf).splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[2] == "R_AARCH64_RELATIVE":
            try:
                relative[int(parts[0], 16)] = int(parts[-1], 16)
            except ValueError:
                pass

    names = {}
    for line in run(args.nm, "--defined-only", "-C", args.elf).splitlines():
        m = re.match(r"([0-9a-fA-F]+) [TtWw] (.+)$", line)
        if not m:
            continue
        address, name = int(m.group(1), 16), m.group(2)
        # (a file's constructor function first: its name says which file)
        if address not in names or name.startswith("_GLOBAL__sub_I") or name.startswith("_GLOBAL__I"):
            names[address] = name
    addresses = sorted(names)

    def name_of(target):
        if target in names:
            return names[target]
        i = bisect.bisect_right(addresses, target) - 1
        if i < 0:
            return "?"
        return "%s+0x%x" % (names[addresses[i]], target - addresses[i])

    entries = []
    for section in (".preinit_array", ".init_array"):
        if section not in sections:
            continue
        start, size = sections[section]
        for address in range(start, start + size, 8):
            target = relative.get(address)
            entries.append((target, name_of(target) if target is not None else "? (no relocation)"))

    with open(args.out, "w") as f:
        for target, name in entries:
            f.write("%x %s\n" % (target or 0, name.replace("\n", " ")))
    print("ctors.py: %d constructors" % len(entries))
    for index, (target, name) in enumerate(entries):
        print("ctors.py: %4d %8x %s" % (index + 1, target or 0, name))
    if not entries:
        sys.exit("ctors.py: no .init_array in %s" % args.elf)


if __name__ == "__main__":
    main()
