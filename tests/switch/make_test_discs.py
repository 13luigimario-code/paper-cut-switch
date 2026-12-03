#!/usr/bin/env python3
"""Synthetic GameCube disc images for the Switch disc reader's test (tests/switch/nod_switch_test.cpp).

Nothing from a real disc: a made-up game ID, a tiny DOL and apploader, and a file table of random files,
written as ISO, CISO, GCZ and RVZ (stored groups, Zstandard groups when libzstd can be loaded, and packed
groups with runs of junk data). The junk runs are generated with the same lagged Fibonacci generator the
reader regenerates them with, so the RVZ images check the packing and the generator's stepping.

    python3 tests/switch/make_test_discs.py <out folder>
writes disc.iso, disc.ciso, disc.gcz, disc-stored.rvz, disc-zstd.rvz (if libzstd loads) and files.txt
(each file's path, size and SHA-1, for the test to compare).
"""
import ctypes
import ctypes.util
import hashlib
import os
import random
import struct
import sys
import zlib

BLOCK = 0x8000


def be32(v):
    return struct.pack(">I", v)


def make_disc(rng):
    """(the disc's bytes, [(path, data)]): a GameCube layout with a file table"""
    size = 24 << 20
    disc = bytearray(size)
    # junk-looking filler where nothing is (as a real disc's padding is)
    disc[:] = bytes(size)
    head = bytearray(0x440)
    head[0:6] = b"GZZE99"
    head[0x18:0x1C] = bytes(4)
    head[0x1C:0x20] = be32(0xC2339F3D)
    head[0x20:0x20 + 16] = b"PAPER CUT TEST\0\0"
    dol_off = 0x20000
    fst_off = 0x40000
    # the apploader: 0x20 header, its code and trailer sizes
    loader = bytearray(0x20) + bytes(rng.getrandbits(8) for _ in range(0x400))
    loader[0x14:0x18] = be32(0x400)
    loader[0x18:0x1C] = be32(0)
    disc[0x2440:0x2440 + len(loader)] = loader
    # a DOL: one text section of 0x1000 bytes at 0x100
    dol = bytearray(0x100) + bytes(rng.getrandbits(8) for _ in range(0x1000))
    dol[0:4] = be32(0x100)
    dol[0x90:0x94] = be32(0x1000)
    disc[dol_off:dol_off + len(dol)] = dol
    # files: root / a few in the root, a folder with more and a nested one
    tree = [("file", "opening.bin", 70000), ("file", "small.txt", 13),
            ("dir", "data", [("file", "a.dat", 200000), ("file", "empty.bin", 0),
                             ("dir", "nested", [("file", "deep.bin", 3 * BLOCK + 17)])]),
            ("file", "Zlast.bin", 2 * 1024 * 1024 + 5)]
    nodes = [None]  # the root's, filled in last
    names = bytearray(b"\0")
    files = []
    data_at = [0x80000]

    def add(entries, parent, prefix):
        for entry in entries:
            name_off = len(names)
            names.extend(entry[1].encode() + b"\0")
            if entry[0] == "file":
                body = bytes(rng.getrandbits(8) for _ in range(entry[2]))
                off = data_at[0]
                disc[off:off + len(body)] = body
                data_at[0] = (off + len(body) + 0x7FF) & ~0x7FF
                nodes.append((0, name_off, off, len(body)))
                files.append((prefix + entry[1], body))
            else:
                index = len(nodes)
                nodes.append(None)
                add(entry[2], index, prefix + entry[1] + "/")
                nodes[index] = (1, name_off, parent, len(nodes))
    add(tree, 0, "")
    nodes[0] = (1, 0, 0, len(nodes))
    fst = bytearray()
    for kind, name_off, a, b in nodes:
        fst += be32(kind << 24 | name_off) + be32(a) + be32(b)
    fst += names
    disc[fst_off:fst_off + len(fst)] = fst
    head[0x420:0x424] = be32(dol_off)
    head[0x424:0x428] = be32(fst_off)
    head[0x428:0x42C] = be32(len(fst))
    head[0x42C:0x430] = be32(len(fst))
    disc[0:0x440] = head
    # a stretch of junk data (as real discs pad with): checks RVZ's junk runs
    junk_seed = [rng.getrandbits(32) for _ in range(17)]
    junk_at = 0x1000000
    disc[junk_at:junk_at + 3 * BLOCK] = lfg_bytes(junk_seed, junk_at, 3 * BLOCK)
    return bytes(disc), files, (junk_seed, junk_at, 3 * BLOCK)


class Lfg:
    K, J = 521, 32

    def __init__(self, seed):
        b = list(seed) + [0] * (self.K - 17)
        for i in range(17, self.K):
            b[i] = ((b[i - 17] << 23) ^ (b[i - 16] >> 9) ^ b[i - 1]) & 0xFFFFFFFF
        self.b = [(x & 0xFF00FFFF) | ((x >> 2) & 0x00FF0000) for x in b]
        self.pos = 0
        for _ in range(4):
            self.step()

    def step(self):
        b = self.b
        for i in range(self.J):
            b[i] ^= b[i + self.K - self.J]
        for i in range(self.J, self.K):
            b[i] ^= b[i - self.J]

    def skip(self, n):
        self.pos += n
        while self.pos >= self.K * 4:
            self.step()
            self.pos -= self.K * 4

    def take(self, n):
        out = bytearray()
        while n > 0:
            word = self.b[self.pos // 4]
            out.append((word >> (24 - 8 * (self.pos % 4))) & 0xFF)
            n -= 1
            self.pos += 1
            if self.pos == self.K * 4:
                self.step()
                self.pos = 0
        return bytes(out)


def lfg_bytes(seed, disc_offset, n):
    """a junk run as RVZ regenerates it: from its seed, advanced to the run's place in its 0x8000-byte block"""
    g = Lfg(seed)
    g.skip(disc_offset % BLOCK)
    return g.take(n)


def write_ciso(disc, path, block=0x20000):
    blocks = (len(disc) + block - 1) // block
    present = []
    body = bytearray()
    for i in range(blocks):
        chunk = disc[i * block:(i + 1) * block]
        if any(chunk):
            present.append(1)
            body += chunk.ljust(block, b"\0")
        else:
            present.append(0)
    head = bytearray(0x8000)
    head[0:4] = b"CISO"
    head[4:8] = struct.pack("<I", block)
    head[8:8 + blocks] = bytes(present)
    with open(path, "wb") as f:
        f.write(head + body)


def write_gcz(disc, path, block=0x4000):
    blocks = (len(disc) + block - 1) // block
    pointers, hashes, body = [], [], bytearray()
    for i in range(blocks):
        chunk = disc[i * block:(i + 1) * block]
        packed = zlib.compress(chunk)
        if i % 7 == 3 or len(packed) >= len(chunk):  # (some stored uncompressed, as GCZ allows)
            pointers.append(len(body) | (1 << 63))
            body += chunk
        else:
            pointers.append(len(body))
            body += packed
        hashes.append(zlib.adler32(chunk))
    head = struct.pack("<IIQQII", 0xB10BC001, 0, len(body), len(disc), block, blocks)
    with open(path, "wb") as f:
        f.write(head)
        f.write(b"".join(struct.pack("<Q", p) for p in pointers))
        f.write(b"".join(struct.pack("<I", h) for h in hashes))
        f.write(body)


def load_zstd():
    for name in (ctypes.util.find_library("zstd"), "libzstd.so.1", "libzstd.dylib"):
        if not name:
            continue
        try:
            lib = ctypes.CDLL(name)
        except OSError:
            continue
        lib.ZSTD_compressBound.restype = ctypes.c_size_t
        lib.ZSTD_compress.restype = ctypes.c_size_t
        lib.ZSTD_compress.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int]
        lib.ZSTD_isError.argtypes = [ctypes.c_size_t]

        def compress(data, lib=lib):
            cap = lib.ZSTD_compressBound(len(data))
            out = ctypes.create_string_buffer(cap)
            n = lib.ZSTD_compress(out, cap, data, len(data), 3)
            assert not lib.ZSTD_isError(n)
            return out.raw[:n]
        return compress
    return None


def write_rvz(disc, path, junk, compress=None, chunk=0x20000):
    """RVZ for a GameCube disc: one raw data region from 0x80, groups of chunk bytes; the junk stretch packed"""
    junk_seed, junk_at, junk_len = junk
    region_off, region_size = 0x80, len(disc) - 0x80
    aligned = region_off - region_off % BLOCK
    groups_n = (region_size + region_off - aligned + chunk - 1) // chunk
    groups, body = [], bytearray()
    data_start = 0x10000  # (the tables and groups after the headers)
    for g in range(groups_n):
        start = aligned + g * chunk
        data = disc[start:start + chunk]
        packed_size = 0
        if start <= junk_at < start + chunk:
            # literal up to the junk, the junk run (its seed), literal after
            pre = junk_at - start
            jn = min(junk_len, len(data) - pre)
            post = len(data) - pre - jn
            packed = bytearray()
            if pre:
                packed += be32(pre) + data[:pre]
            packed += be32(0x80000000 | jn) + b"".join(be32(w) for w in junk_seed)
            if post:
                packed += be32(post) + data[pre + jn:]
            data, packed_size = bytes(packed), len(packed)
        elif not any(data):
            groups.append((0, 0, 0))
            continue
        stored, flag = data, 0
        if compress is not None:
            c = compress(data)
            if len(c) < len(data):
                stored, flag = c, 0x80000000
        while (data_start + len(body)) % 4:
            body.append(0)
        groups.append(((data_start + len(body)) >> 2, flag | len(stored), packed_size))
        body += stored
    raw_table = struct.pack(">QQII", region_off, region_size, 0, groups_n)
    group_table = b"".join(struct.pack(">III", *g) for g in groups)
    if compress is not None:
        raw_stored, group_stored = compress(raw_table), compress(group_table)
    else:
        raw_stored, group_stored = raw_table, group_table
    raw_off = data_start + len(body)
    group_off = raw_off + len(raw_stored)
    h2 = bytearray(0xDC)
    h2[0:4] = be32(1)
    h2[4:8] = be32(5 if compress is not None else 0)
    h2[8:12] = be32(3)
    h2[12:16] = be32(chunk)
    h2[0x10:0x90] = disc[:0x80]
    h2[0xB4:0xB8] = be32(1)
    h2[0xB8:0xC0] = struct.pack(">Q", raw_off)
    h2[0xC0:0xC4] = be32(len(raw_stored))
    h2[0xC4:0xC8] = be32(len(groups))
    h2[0xC8:0xD0] = struct.pack(">Q", group_off)
    h2[0xD0:0xD4] = be32(len(group_stored))
    h1 = bytearray(0x48)
    h1[0:4] = b"RVZ\x01"
    h1[4:8] = be32(0x00030000)
    h1[8:12] = be32(0x00030000)
    h1[12:16] = be32(len(h2))
    h1[0x24:0x2C] = struct.pack(">Q", len(disc))
    out = bytearray(h1 + h2)
    out = out.ljust(data_start, b"\0") + body + raw_stored + group_stored
    h1[0x2C:0x34] = struct.pack(">Q", len(out))
    out[0:0x48] = h1
    with open(path, "wb") as f:
        f.write(out)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out, exist_ok=True)
    rng = random.Random(1234)
    disc, files, junk = make_disc(rng)
    with open(os.path.join(out, "disc.iso"), "wb") as f:
        f.write(disc)
    write_ciso(disc, os.path.join(out, "disc.ciso"))
    write_gcz(disc, os.path.join(out, "disc.gcz"))
    write_rvz(disc, os.path.join(out, "disc-stored.rvz"), junk)
    compress = load_zstd()
    if compress is not None:
        write_rvz(disc, os.path.join(out, "disc-zstd.rvz"), junk, compress)
    with open(os.path.join(out, "files.txt"), "w") as f:
        for name, body in files:
            f.write(f"{name}\t{len(body)}\t{hashlib.sha1(body).hexdigest()}\n")
        f.write(f"@disc\t{len(disc)}\t{hashlib.sha1(disc).hexdigest()}\n")
    print(f"wrote {len(files)} files' disc as ISO, CISO, GCZ, RVZ{' (and Zstandard RVZ)' if compress else ''} to {out}")


if __name__ == "__main__":
    main()
