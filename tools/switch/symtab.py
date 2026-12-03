#!/usr/bin/env python3
"""The Switch build's symbol table (port/switch/dl_switch.c): the linked program's own names, for mods and the
randomizers' lookups by name (dlsym) and crash reports (dladdr).

    symtab.py --nm <nm> <program.elf> <out symbols.txt>

Writes "@anchor <offset>" (portSwitchDlAnchor's), then "<offset> <name>" for each global function and variable
the program defines, sorted by name. Offsets are from the load address (an NRO is linked at 0). C++'s mangled
names are left out: mods reach the game through C names, and the table stays small."""
import argparse
import subprocess
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nm", required=True)
    ap.add_argument("elf")
    ap.add_argument("out")
    args = ap.parse_args()
    text = subprocess.run([args.nm, "--defined-only", "--extern-only", "-P", args.elf], check=True,
                          capture_output=True, text=True).stdout
    symbols = {}
    anchor = None
    for line in text.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        name, kind, value = parts[0], parts[1], parts[2]
        if kind not in "TtDdBbRrVvWw" or name.startswith("_Z") or name.startswith("__"):
            continue
        try:
            offset = int(value, 16)
        except ValueError:
            continue
        if name == "portSwitchDlAnchor":
            anchor = offset
        symbols.setdefault(name, offset)
    if anchor is None:
        sys.exit("symtab.py: no portSwitchDlAnchor in %s (port/switch/dl_switch.c not linked?)" % args.elf)
    with open(args.out, "w", newline="\n") as f:
        f.write("@anchor %x\n" % anchor)
        for name in sorted(symbols):
            f.write("%x %s\n" % (symbols[name], name))
    print("symtab.py: %d symbols" % len(symbols))


if __name__ == "__main__":
    main()
