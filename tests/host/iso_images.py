#!/usr/bin/env python3
"""iso_images.py - ISO 9660 volumes for tests/host/test_iso.c, tests/fuzz/fuzz_ext.c and tests/linux/lxext.c.

    iso_images.py OUTDIR           unpack the volumes
    iso_images.py --seeds HEADER   the small ones, as C
    iso_images.py --make           make them all again, with xorriso and genisoimage

The programs that make most of the world's discs made these: xorriso, and genisoimage, whose way with deep directories
is another. They are kept packed in iso_volumes.xz, as ext_images.py's are, whose texts (NAME.txt) these have too.

"o PATH" is there, and no more is said of it.

`hand` is this file's own, for what neither writes into a small volume: a file in three pieces, one with what else is
kept before its data, one that belongs to another, one in stripes, a compressed one, links whose text is cut up and goes
on elsewhere, a name in pieces, a link in two pieces with a wrong text ("b PATH": it is listed, and nothing opens it).
"""

import datetime
import os
import struct
import subprocess
import sys
import tempfile

from ext_images import ENV, WHEN, Tree, link_text, main, write
from fat_images import content

PACKED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "iso_volumes.xz")
B = 2048


def run(*args):
    r = subprocess.run(args, env=dict(ENV, SOURCE_DATE_EPOCH=str(WHEN)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        sys.exit("iso_images.py: %s: %d\n%s" % (" ".join(args), r.returncode, r.stdout.decode(errors="replace")))


def rock(t, many, link):
    t.put("/empty", 0)
    t.put("/one", 1)
    t.put("/block", 2048)
    t.put("/page and one", 4097)
    t.put("/big", 3000001)
    t.put("/" + "n" * 240, 9)
    t.put("/\u0645\u0644\u0641 \u65e5\u672c\u8a9e \u00e9t\u00e9", 1234)
    t.link("/short", 20)
    t.link("/long", link)
    t.mkdir("/many")
    for i in range(many):
        t.put("/many/a file with number %d of a good many" % i, i % 40)
    deep = ""
    for i in range(12):
        deep += "/level%d" % i
        t.mkdir(deep)
    t.put(deep + "/bottom", 77)
    os.mkfifo(t.top + "/pipe", 0o600)
    t.lines.append("p /pipe")
    os.mknod(t.top + "/disk", 0o60640, os.makedev(8, 1))
    os.mknod(t.top + "/terminal", 0o20620, os.makedev(4, 1))
    t.lines += ["n /disk", "n /terminal"]


def unicode(t):
    t.put("/empty", 0)
    t.put("/Read Me.txt", 700)
    t.put("/big", 1500000)
    t.put("/\u0645\u0644\u0641 \u65e5\u672c\u8a9e \u00e9t\u00e9", 1234)
    t.put("/" + "w" * 60, 10)
    t.mkdir("/Some Folder")
    t.mkdir("/Some Folder/Below")
    t.put("/Some Folder/Below/x", 5000)


def plain(t):
    """Names that need no change but their letters' size, which this reader makes small."""
    t.put("/readme.txt", 700)
    t.put("/noend", 4096)
    t.put("/big.bin", 100000)
    t.mkdir("/sub")
    t.put("/sub/a.b", 3)
    t.mkdir("/sub/empty")


def volume(out, name, fill, *maker):
    with tempfile.TemporaryDirectory() as top:
        t = Tree(top)
        fill(t)
        t.settle()
        img = os.path.join(out, name + ".img")
        run(*maker, "-V", "TESTVOLUME", "-o", img, top)
        # genisoimage gives the volume its own time, and whoever runs it as the maker: neither is read.
    write(out, name, t.lines)


# ---- by hand ----

def both16(n):
    return struct.pack("<H", n) + struct.pack(">H", n)


def both32(n):
    return struct.pack("<I", n) + struct.pack(">I", n)


def field(sig, data, version=1):
    return sig + bytes([4 + len(data), version]) + data


def px(mode, links=1, uid=0, gid=0):
    return field(b"PX", both32(mode) + both32(links) + both32(uid) + both32(gid) + both32(0))


def nm(name, flags=0):
    return field(b"NM", bytes([flags]) + name)


def record(name, block, size, flags, extra=b"", kept=0, stripes=(0, 0)):
    d = datetime.datetime.fromtimestamp(WHEN, datetime.timezone.utc) + datetime.timedelta(hours=3)
    when = bytes([d.year - 1900, d.month, d.day, d.hour, d.minute, d.second, 12])   # three hours east
    r = both32(block) + both32(size) + when + bytes([flags, *stripes]) + both16(1) + bytes([len(name)]) + name
    r += bytes(1 - len(name) % 2) + extra
    r += bytes(len(r) % 2)
    return bytes([len(r) + 2, kept]) + r


def by_hand(out):
    long = link_text(900)
    disc = {}
    root, sub, more = 20, 21, 22

    def put(block, data):
        for at in range(0, max(len(data), 1), B):
            disc[block + at // B] = data[at:at + B].ljust(B, b"\0")

    pieces = content(2 * B + 3 * B + 1000, 1)
    put(30, pieces[:2 * B])
    put(40, pieces[2 * B:5 * B])
    put(50, pieces[5 * B:])
    put(60, b"what else is kept".ljust(2 * B) + content(5000, 2))
    put(70, content(300, 3))
    put(80, content(3 * B, 4))

    def part(piece, flags=0):
        return bytes([flags, len(piece)]) + piece

    def link(s):
        """The link's parts: the root, and each name between two slashes."""
        parts = [bytes([8, 0])] if s.startswith("/") else []
        for name in s.strip("/").split("/"):
            parts += [part(name[i:i + 90].encode(), 1 if i + 90 < len(name) else 0) for i in range(0, len(name), 90)]
        return parts

    # The parts of the long link, a few to a field, half of the fields in the block of what goes on elsewhere.
    fields, now = [], b""
    for p in link(long):
        if len(now) + len(p) > 200:
            fields.append(now)
            now = b""
        now += p
    fields.append(now)
    elsewhere = b"".join(field(b"SL", bytes([1 if i < len(fields) - 1 else 0]) + f) for i, f in enumerate(fields))
    second = 600   # and then in the same block, further on
    split = elsewhere.index(b"SL", 210)
    first = elsewhere[:split] + field(b"CE", both32(more) + both32(second) + both32(len(elsewhere) - split))
    up = field(b"SL", b"\0" + bytes([4, 0]) + bytes([4, 0]) + part(b"target") + bytes([2, 0]) + part(b"ab", 1) + part(b"cd"))
    names = field(b"ER", bytes([10, 0, 0, 1]) + b"IEEE_P1282")
    put(more, ((first.ljust(second, b"\0") + elsewhere[split:]).ljust(1800, b"\0") + up).ljust(1900, b"\0") + names)

    def go(offset, length):
        return field(b"CE", both32(more) + both32(offset) + both32(length))

    top = record(b"\0", root, B, 2, field(b"SP", b"\xbe\xef\0") + px(0o40755, 3) + go(1900, 18))
    top += record(b"\1", root, B, 2, px(0o40755, 3))
    f = 0o100644
    top += record(b"PIECES.;1", 30, 2 * B, 0x80, px(f) + nm(b"pieces"))
    top += record(b"PIECES.;1", 40, 3 * B, 0x80, px(f) + nm(b"pieces"))
    top += record(b"PIECES.;1", 50, 1000, 0, px(f) + nm(b"pieces"))
    top += record(b"SHORT.;1", 30, 1000, 0x80, px(f) + nm(b"short piece"))
    top += record(b"SHORT.;1", 40, 3 * B, 0, px(f) + nm(b"short piece"))
    top += record(b"KEPT.;1", 60, 5000, 0, px(f, uid=1000, gid=100) + nm(b"kept"), kept=2)
    top += record(b"NAME.;1", 70, 300, 4, px(f) + nm(b"name's other half"))
    top += record(b"NAME.;1", 70, 300, 0, px(f, links=2) + nm(b"na", 1) + nm(b"me in ", 1) + nm(b"pieces") +
                  field(b"TF", bytes([0x82]) + b"2023111422132000\0"))
    top += record(b"PACKED.;1", 70, 300, 0, px(f) + nm(b"packed") + field(b"ZF", b"pz\x04\x0f" + both32(5000)))
    top += record(b"STRIPES.;1", 70, 300, 0, px(f) + nm(b"stripes"), stripes=(1, 1))
    top += record(b"SHUT.;1", 70, 300, 0, px(0o106755) + nm(b"shut"))
    top += record(b"SUB", sub, B, 2, px(0o40700, 2) + nm(b"sub"))
    top += record(b"LINK.;1", 0, 0, 0, px(0o120777) + nm(b"link") + go(0, len(first)))
    top += record(b"UP.;1", 0, 0, 0, px(0o120777) + nm(b"up") + go(1800, len(up)))
    # A link in two pieces, whose text has a part longer than what is there.
    torn = px(0o120777) + nm(b"torn") + field(b"SL", b"\0" + bytes([0, 9]) + b"abc")
    top += record(b"TORN.;1", 70, B, 0x80, torn) + record(b"TORN.;1", 71, 300, 0, torn)
    assert len(top) <= B
    put(root, top)
    below = record(b"\0", sub, B, 2, px(0o40700, 2)) + record(b"\1", root, B, 2, px(0o40755, 3))
    below += record(b"X.;1", 80, 3 * B, 0, px(f) + nm(b"x"))
    put(sub, below)

    d = bytearray(B)
    d[:8] = b"\1CD001\1\0"
    d[40:72] = b"BYHAND".ljust(32)
    d[80:88] = both32(100)
    d[120:124] = d[124:128] = both16(1)
    d[128:132] = both16(B)
    d[156:190] = record(b"\0", root, B, 2)
    d[881] = 1
    put(16, bytes(d))
    put(17, b"\xffCD001\1")
    with open(os.path.join(out, "hand.img"), "wb") as f:
        for block in range(100):
            f.write(disc.get(block, bytes(B)))
    write(out, "hand", ["f %d 1 /pieces" % (5 * B + 1000), "f 5000 2 /kept", "f 300 3 /name in pieces", "d /sub",
                        "f %d 4 /sub/x" % (3 * B), "l 900 /link", "o /short piece", "o /packed", "o /stripes", "o /shut", "o /up",
                        "b /torn"])


def tiny(t):
    t.mkdir("/d")
    t.mkdir("/d/e")
    t.put("/d/e/f", 700)
    t.put("/a", 5000)
    t.link("/long", 200)


def deep(t):
    tiny(t)
    at = ""
    for i in range(9):
        at += "/%d" % i
        t.mkdir(at)
    t.put(at + "/f", 10)


def made(out):
    xorriso = ["xorriso", "-as", "mkisofs", "-quiet"]
    old = ["genisoimage", "-quiet"]
    volume(out, "rock", lambda t: rock(t, 1200, 1000), *xorriso, "-R", "-J", "-joliet-long")
    # genisoimage goes round for ever on a link of 600 characters.
    volume(out, "rock-old", lambda t: rock(t, 300, 300), *old, "-R")
    volume(out, "joliet", unicode, *old, "-J")
    volume(out, "plain", plain, *old, "-iso-level", "1")
    volume(out, "tiny-rock", tiny, *xorriso, "-R", "-J")
    volume(out, "tiny-deep", deep, *old, "-R")
    volume(out, "tiny-joliet", lambda t: (t.mkdir("/D"), t.put("/D/f \u00e9", 700), t.put("/a", 3000)), *old, "-J")
    by_hand(out)


if __name__ == "__main__":
    main(made, PACKED, lambda name: name.startswith("tiny") or name == "hand")
