#!/usr/bin/env python3
"""The Switch build's list of the program's constructors (port/switch/platform_switch.c logs each by name as it
runs them, so a start-up that dies before main says where).

    ctors.py --readelf <readelf> --nm <nm> <program.elf> <out ctors.txt>

Writes "<offset> <name>" for each entry of .preinit_array then .init_array, in the order they run. An NRO is
linked at 0 and is position independent, so each entry is a relative relocation: packed (libnx's switch.specs links
with -z pack-relative-relocs, RELR), the function's offset is the entry itself; as a RELA, its addend. A file's constructor is usually its _GLOBAL__sub_I_<file> function, local, so every symbol is read."""
import argparse
import bisect
import re
import struct
import subprocess
import sys


def section_contents(path):
    """{name: (address, bytes)} of an ELF64 little-endian file's sections"""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        sys.exit("ctors.py: %s is not a 64-bit little-endian ELF" % path)
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    headers = []
    for i in range(shnum):
        name, kind, _, address, offset, size = struct.unpack_from("<IIQQQQ", data, shoff + i * shentsize)
        headers.append((name, kind, address, offset, size))
    strtab = headers[shstrndx]
    out = {}
    for name, kind, address, offset, size in headers:
        start = strtab[3] + name
        label = data[start:data.index(b"\0", start)].decode()
        out[label] = (address, data[offset:offset + size] if kind != 8 else b"")  # (8: SHT_NOBITS)
    return out


def run(*cmd):
    return subprocess.run(list(cmd), check=True, capture_output=True, text=True).stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--readelf", required=True)
    ap.add_argument("--nm", required=True)
    ap.add_argument("elf")
    ap.add_argument("out")
    args = ap.parse_args()

    sections = section_contents(args.elf)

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
        start, contents = sections[section]
        for i in range(0, len(contents) - 7, 8):
            # (a RELA's addend if there is one, else the value in place: RELR's)
            target = relative.get(start + i, struct.unpack_from("<Q", contents, i)[0])
            entries.append((target, name_of(target)))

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
