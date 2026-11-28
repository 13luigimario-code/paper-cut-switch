#!/usr/bin/env python3
"""Synthetic stand-ins for mods that come as a whole disc, for the disc patch and modded image rows
(tests/port/testpass/mods_discpatch_*.json, mods_discimage_*.json, their "user_gen"): made at test time, nothing
committed, no game data and no copy of anyone's disc. A tiny made-up GameCube image stands in for the player's disc
(the US release's ID, a file table with msg/US/aaa_00.txt and rel/aaa.rel of made-up text), named in the user
folder's library.txt as the launcher keeps a disc; the mods change it: a line over aaa_00.txt (read in the game
through the overlay, over the real disc's file) and 16 bytes of aaa.rel (code Paper Cut doesn't run: counted, not
kept).

  DEST/base_disc.iso         the stand-in for the player's disc (and DEST/../library.txt naming it)
  DEST/ttydplus_test.xdelta  a VCDIFF patch (xdelta3's format, as TTYD+ ships) from it to the changed image
  DEST/modded.iso            (with "image") the changed image itself, as a modded image is
  DEST/compressed.rvz        (with "image") a few bytes named as a compressed image (only its name is read)

  make_disc_mods.py DEST [image]"""
import os
import struct
import sys

BASE_TEXT = b"synthetic stand-in for the disc's aaa_00.txt" + b" " * 40 + b"\n"
PATCH_TEXT = b"synthetic text from a disc patch over aaa_00.txt\n"
IMAGE_TEXT = b"synthetic text from a modded disc image over aaa_00.txt\n"
REL = b"synthetic stand-in for a rel file " * 16
CODE = b"synthetic code!!"
DOL_AT, FST_AT, DATA_AT = 0x3000, 0x4000, 0x8000


def image(text_over, code):
    """A GameCube image: the header (G8ME01, the GameCube mark), an empty apploader and main.dol, a file table of
    /msg/US/aaa_00.txt and /rel/aaa.rel, their data."""
    aaa = bytearray(BASE_TEXT)
    if text_over:
        aaa[:len(text_over)] = text_over
    rel = bytearray(REL)
    if code:
        rel[0x100:0x100 + len(CODE)] = CODE
    files = [("aaa_00.txt", bytes(aaa)), ("aaa.rel", bytes(rel))]
    # entries: root, msg/ (dir), US/ (dir), aaa_00.txt, rel/ (dir), aaa.rel
    names = b""
    offs = {}
    for n in ("msg", "US", "aaa_00.txt", "rel", "aaa.rel"):
        offs[n] = len(names)
        names += n.encode() + b"\0"
    at_aaa, at_rel = DATA_AT, DATA_AT + 0x1000
    ent = [
        (1, 0, 0, 6),
        (1, offs["msg"], 0, 4),
        (1, offs["US"], 1, 4),
        (0, offs["aaa_00.txt"], at_aaa, len(files[0][1])),
        (1, offs["rel"], 0, 6),
        (0, offs["aaa.rel"], at_rel, len(files[1][1])),
    ]
    fst = b"".join(struct.pack(">II", (d << 24) | n, a) + struct.pack(">I", b) for d, n, a, b in ent) + names
    img = bytearray(at_rel + 0x1000)
    img[0:6] = b"G8ME01"
    img[0x1C:0x20] = struct.pack(">I", 0xC2339F3D)
    img[0x20:0x40] = b"Synthetic test disc (no data)".ljust(32, b"\0")
    img[0x420:0x42C] = struct.pack(">III", DOL_AT, FST_AT, len(fst))
    img[FST_AT:FST_AT + len(fst)] = fst
    img[at_aaa:at_aaa + len(files[0][1])] = files[0][1]
    img[at_rel:at_rel + len(files[1][1])] = files[1][1]
    return bytes(img)


def varint(n):
    out = [n & 0x7F]
    n >>= 7
    while n:
        out.append(0x80 | (n & 0x7F))
        n >>= 7
    return bytes(reversed(out))


def vcdiff(source, target):
    """One window over the whole source: runs of equal bytes copied from it, the rest added (the default code table:
    1 = ADD with its size after, 19 = COPY with its size after, address mode 0: an offset in the source)."""
    assert len(source) == len(target)
    data, inst, addr = bytearray(), bytearray(), bytearray()
    i = 0
    while i < len(target):
        j = i
        if source[i] == target[i]:
            while j < len(target) and source[j] == target[j]:
                j += 1
            inst += b"\x13" + varint(j - i)
            addr += varint(i)
        else:
            while j < len(target) and source[j] != target[j]:
                j += 1
            inst += b"\x01" + varint(j - i)
            data += target[i:j]
        i = j
    body = varint(len(target)) + b"\x00" + varint(len(data)) + varint(len(inst)) + varint(len(addr)) + data + inst + addr
    return b"\xd6\xc3\xc4\x00\x00" + b"\x01" + varint(len(source)) + varint(0) + varint(len(body)) + body


def main():
    dest = os.path.abspath(sys.argv[1])
    with_image = len(sys.argv) > 2 and sys.argv[2] == "image"
    os.makedirs(dest, exist_ok=True)
    base = image(None, False)
    with open(os.path.join(dest, "base_disc.iso"), "wb") as f:
        f.write(base)
    with open(os.path.join(os.path.dirname(dest), "library.txt"), "w", newline="\n", encoding="utf-8") as f:
        f.write(os.path.join(dest, "base_disc.iso").replace("\\", "/") + "\n")
    if with_image:
        with open(os.path.join(dest, "modded.iso"), "wb") as f:
            f.write(image(IMAGE_TEXT, True))
        with open(os.path.join(dest, "compressed.rvz"), "wb") as f:
            f.write(b"synthetic stand-in named as a compressed disc image\n")
    else:
        with open(os.path.join(dest, "ttydplus_test.xdelta"), "wb") as f:
            f.write(vcdiff(base, image(PATCH_TEXT, True)))


if __name__ == "__main__":
    main()
