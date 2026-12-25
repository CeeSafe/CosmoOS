#!/usr/bin/env python3
"""exfat_images.py - exFAT volumes for tests/host/test_fat.c, written from Microsoft's published description of the format.

    exfat_images.py OUTDIR
    exfat_images.py --seeds HEADER   a small one, as C, for tests/fuzz/fuzz_fat.c and tests/linux/lxext.c

Each NAME.img has a NAME.txt beside it, as fat_images.py's: "d PATH" or "f SIZE SEED PATH", and "v VALID SIZE SEED PATH"
for a file of which only the first VALID bytes were ever written. fsck.exfat (exfatprogs) finds nothing wrong with them.
"""

import os
import struct
import sys

from fat_images import content

WHEN = (43 << 9 | 11 << 5 | 14) << 16 | 22 << 11 | 13 << 5 | 20 // 2   # 2023-11-14 22:13:20, 1700000000


def checksum16(data):
    s = 0
    for i, b in enumerate(data):
        if i not in (2, 3):
            s = ((s & 1) << 15) + (s >> 1) + b & 0xFFFF
    return s


def checksum32(data, skip=()):
    s = 0
    for i, b in enumerate(data):
        if i not in skip:
            s = ((s & 1) << 31) + (s >> 1) + b & 0xFFFFFFFF
    return s


def upcase(c):
    u = chr(c).upper() if not 0xD800 <= c < 0xE000 else chr(c)
    return ord(u) if len(u) == 1 and ord(u) < 0x10000 else c


UPCASE = [upcase(c) for c in range(65536)]


def squeezed(table):
    """The table as it is kept: 0xFFFF and a number stand for that many letters that are their own capitals."""
    out, c = b"", 0
    while c < len(table):
        n = 0
        while c + n < len(table) and table[c + n] == c + n and n < 0xFFFF:
            n += 1
        out += struct.pack("<HH", 0xFFFF, n) if n > 2 else struct.pack("<H", table[c])
        c += n if n > 2 else 1
    return out


class Volume:
    def __init__(self, megabytes, sector, per_cluster):
        self.sector, self.cluster = sector, sector * per_cluster
        self.sectors = (megabytes << 20) // sector
        self.table_at = 128
        guess = self.sectors // per_cluster
        self.table_sectors = (guess * 4 + 8 + sector - 1) // sector
        self.heap = (self.table_at + self.table_sectors + per_cluster - 1) // per_cluster * per_cluster
        self.clusters = (self.sectors - self.heap) // per_cluster
        self.per_cluster = per_cluster
        self.data = bytearray(self.sectors * sector)
        self.table = [0xFFFFFFF8, 0xFFFFFFFF] + [0] * self.clusters
        self.used = [False] * (self.clusters + 2)
        self.next = 2
        self.lines = []

    def take(self, n, apart=False):
        """N free clusters; `apart`, every other one, and what lies between is for others."""
        out = []
        c = self.next if not apart else self.next + 1
        while len(out) < n:
            if not self.used[c]:
                out.append(c)
                self.used[c] = True
                c += 1 if apart else 0
            c += 1
        while self.used[self.next]:
            self.next += 1
        return out

    def store(self, data, apart=False, chain=None):
        """Its first cluster, and whether the table says nothing of it."""
        if not data:
            return 0, False
        n = (len(data) + self.cluster - 1) // self.cluster
        cs = self.take(n, apart)
        together = all(b == a + 1 for a, b in zip(cs, cs[1:])) and not chain
        for i, c in enumerate(cs):
            at = self.heap * self.sector + (c - 2) * self.cluster
            piece = data[i * self.cluster:(i + 1) * self.cluster]
            self.data[at:at + len(piece)] = piece
            tail = self.cluster - len(piece)
            self.data[at + len(piece):at + self.cluster] = b"\xEE" * tail if chain is None else bytes(tail)
            if not together:
                self.table[c] = cs[i + 1] if i + 1 < n else 0xFFFFFFFF
        return cs[0], together

    def entry(self, name, first, together, size, valid, directory):
        units = name.encode("utf-16-le")
        n = len(units) // 2
        h = 0
        for i in range(n):
            u = UPCASE[units[2 * i] | units[2 * i + 1] << 8]
            for b in (u & 255, u >> 8):
                h = ((h & 1) << 15) + (h >> 1) + b & 0xFFFF
        parts = (n + 14) // 15
        flags = (1 if first else 0) | (2 if together else 0)
        out = bytearray(struct.pack("<BBHHHIII5B7x", 0x85, 1 + parts, 0, 0x10 if directory else 0x20, 0, WHEN, WHEN, WHEN,
                                    0, 0, 0x80, 0x80, 0x80))
        out += struct.pack("<BBBBHHQIIQ", 0xC0, flags, 0, n, h, 0, valid, 0, first, size)
        for i in range(parts):
            out += bytes([0xC1, 0]) + units[30 * i:30 * i + 30].ljust(30, b"\0")
        struct.pack_into("<H", out, 2, checksum16(out))
        return bytes(out)

    def tree(self, what, path=""):
        """The bytes of a directory: `what` is a list of names, each with a dict of its own kind."""
        out = bytearray()
        for name, w in what:
            full = path + "/" + name
            if "gone" in w:   # erased: the same entries with the top bit off
                e = bytearray(self.entry(name, 0, False, 0, 0, False))
                for at in range(0, len(e), 32):
                    e[at] &= 0x7F
                out += e
            elif "dir" in w:
                self.lines.append("d " + full)
                body = self.tree(w["dir"], full).ljust(self.cluster, b"\0")
                size = (len(body) + self.cluster - 1) // self.cluster * self.cluster
                first, together = self.store(body.ljust(size, b"\0"), w.get("apart", False))
                out += self.entry(name, first, together, size, size, True)
            else:
                size, seed, valid = w["size"], w["seed"], w.get("valid", w["size"])
                data = content(size, seed)[:valid] + b"\xDD" * (size - valid)
                first, together = self.store(data, w.get("apart", False))
                out += self.entry(name, first, together, size, valid, False)
                self.lines.append("f %d %d %s" % (size, seed, full) if valid == size else
                                  "v %d %d %d %s" % (valid, size, seed, full))
        return bytes(out)

    def finish(self, what, out, name):
        bitmap_size = (self.clusters + 7) // 8
        bitmap = self.take((bitmap_size + self.cluster - 1) // self.cluster)
        table = squeezed(UPCASE)
        up, _ = self.store(table, chain=True)
        root = bytearray(struct.pack("<BB22s8x", 0x83, 10, "TESTVOLUME".encode("utf-16-le")))
        root += struct.pack("<BB18xIQ", 0x81, 0, bitmap[0], bitmap_size)
        root += struct.pack("<B3xI12xIQ", 0x82, checksum32(table), up, len(table))
        root += self.tree(what)
        first, _ = self.store(bytes(root) + bytes(32), chain=True, apart=True)
        for a, b in zip(bitmap, bitmap[1:] + [0xFFFFFFFF]):
            self.table[a] = b
        bits = bytearray(bitmap_size)
        for c in range(self.clusters):
            if self.used[c + 2]:
                bits[c // 8] |= 1 << c % 8
        at = self.heap * self.sector + (bitmap[0] - 2) * self.cluster
        self.data[at:at + bitmap_size] = bits
        t = b"".join(struct.pack("<I", v) for v in self.table)
        self.data[self.table_at * self.sector:self.table_at * self.sector + len(t)] = t
        boot = bytearray(12 * self.sector)
        percent = sum(self.used) * 100 // self.clusters
        struct.pack_into("<3s8s53xQQIIIIIIHHBBBBB", boot, 0, b"\xEB\x76\x90", b"EXFAT   ", 0, self.sectors, self.table_at,
                         self.table_sectors, self.heap, self.clusters, first, 0x12345678, 0x100, 0,
                         self.sector.bit_length() - 1, self.per_cluster.bit_length() - 1, 1, 0x80, percent)
        boot[120:510] = b"\xF4" * 390
        boot[510:512] = b"\x55\xAA"
        for i in range(1, 9):
            boot[(i + 1) * self.sector - 2:(i + 1) * self.sector] = b"\x55\xAA"
        sum32 = struct.pack("<I", checksum32(boot[:11 * self.sector], (106, 107, 112)))
        boot[11 * self.sector:] = sum32 * (self.sector // 4)
        self.data[:len(boot)] = boot
        self.data[len(boot):2 * len(boot)] = boot
        if out is None:
            return
        with open(os.path.join(out, name + ".img"), "wb") as f:
            f.write(self.data)
        with open(os.path.join(out, name + ".txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(self.lines) + "\n")


def tree():
    seed = [0]

    def f(size, **more):
        seed[0] += 1
        return dict(size=size, seed=seed[0], **more)

    deep = [("bottom", f(77))]
    for i in reversed(range(12)):
        deep = [("level%d" % i, {"dir": deep})]
    return [("README.TXT", f(0)), ("lower.txt", f(1)), ("Mixed Case Name.Text", f(511)), ("exact.512", f(512)),
            ("gone.txt", {"gone": 1}), ("page.bin", f(4096)), ("page1.bin", f(4097)), ("big.bin", f(300001, apart=True)),
            ("together.bin", f(700001)), ("begun.bin", f(200000, valid=70001)), ("never.bin", f(5000, valid=0)),
            ("n" * 255, f(9)), ("\u0645\u0644\u0641 \u65e5\u672c\u8a9e \u00e9t\u00e9 \U0001F600.txt", f(1234)),
            ("a directory in pieces", {"dir": [("file number %d of many" % i, f(i)) for i in range(400)], "apart": True}),
            ("EFI", {"dir": [("BOOT", {"dir": [("BOOTX64.EFI", f(20000))]})]})] + deep


def small():
    v = Volume(4, 512, 1)
    v.finish([("one.txt", dict(size=700, seed=1)), ("in pieces.bin", dict(size=1500, seed=2, apart=True)),
              ("begun.bin", dict(size=5000, seed=3, valid=600)),
              ("A Directory", {"dir": [("below", {"dir": [("deep.txt", dict(size=100, seed=4))]})]})], None, None)
    return v.data


def seeds(header):
    """The small volume's sectors that are not zeros, each after its number."""
    img, data = small(), bytearray()
    for lba in range(len(img) // 512):
        b = img[lba * 512:(lba + 1) * 512]
        if any(b):
            data += lba.to_bytes(4, "little") + b
    os.makedirs(os.path.dirname(os.path.abspath(header)), exist_ok=True)
    with open(header, "w") as f:
        f.write("/* Generated by tests/host/exfat_images.py. */\nstatic const uint8_t seed_exfat[%d] = {\n" % len(data))
        f.write("\n".join("    " + ",".join(map(str, data[at:at + 32])) + "," for at in range(0, len(data), 32)) + "\n};\n")


def main():
    if sys.argv[1] == "--seeds":
        seeds(sys.argv[2])
        return
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    Volume(16, 512, 8).finish(tree(), out, "exfat")
    Volume(128, 4096, 32).finish(tree(), out, "exfat128k")


main()
