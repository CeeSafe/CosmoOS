#!/usr/bin/env python3
"""fat_images.py - FAT volumes for tests/host/test_fat.c, made with mtools as scripts/mkimage.sh makes the boot disk.

    fat_images.py OUTDIR

Each NAME.img has a NAME.txt beside it: a line for each thing on it, "d PATH" or "f SIZE SEED PATH". A file's bytes
follow from its size and seed (content), so the test knows them without a copy.
"""

import os
import subprocess
import sys
import tempfile

ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1", LC_ALL="C.UTF-8", TZ="UTC")


def run(*args):
    subprocess.run(args, check=True, env=ENV, stdout=subprocess.DEVNULL)


def content(size, seed):
    """The bytes test_fat.c's byte_at gives: a word of a multiplicative generator for each four."""
    out = bytearray()
    for i in range((size + 3) // 4):
        out += ((((i + 1) * 2654435761) ^ (seed * 40503)) & 0xFFFFFFFF).to_bytes(4, "little")
    return bytes(out[:size])


def volume(out, name, megabytes, longest, *options):
    img = os.path.join(out, name + ".img")
    with open(img, "wb") as f:
        f.truncate(int(megabytes * 1048576))
    run("mformat", "-i", img, *options, "-v", "TESTVOLUME", "-N", "12345678", "::")
    lines = []
    seed = [1]

    def mkdir(path):
        run("mmd", "-i", img, "::" + path)
        lines.append("d " + path)

    def put(path, size, listed=True):
        with tempfile.NamedTemporaryFile() as t:
            t.write(content(size, seed[0]))
            t.flush()
            os.utime(t.name, (1700000000, 1700000000))
            run("mcopy", "-m", "-i", img, t.name, "::" + path)
        if listed:
            lines.append("f %d %d %s" % (size, seed[0], path))
        seed[0] += 1

    # Holes first, so what follows lies in pieces.
    for i in range(40):
        put("/HOLE%d" % i, 1500, listed=False)
    for i in range(0, 40, 2):
        run("mdel", "-i", img, "::/HOLE%d" % i)
        put("/keep-%d.dat" % i, 700)
    for i in range(1, 40, 2):
        run("mdel", "-i", img, "::/HOLE%d" % i)
    put("/README.TXT", 0)
    put("/lower.txt", 1)
    put("/Mixed Case Name.Text", 511)
    put("/exact.512", 512)
    put("/page.bin", 4096)
    put("/page1.bin", 4097)
    put("/big.bin", 300001)
    put("/a.b.c.d", 65536)
    put("/" + "n" * (longest - 4) + ".txt", 9)
    put("/\u0645\u0644\u0641 \u65e5\u672c\u8a9e \u00e9t\u00e9.txt", 1234)
    mkdir("/EFI")
    mkdir("/EFI/BOOT")
    put("/EFI/BOOT/BOOTX64.EFI", 20000)
    mkdir("/a directory with a long name")
    for i in range(120):
        put("/a directory with a long name/file number %d.of many" % i, i)
    deep = ""
    for i in range(12):
        deep += "/level%d" % i
        mkdir(deep)
    put(deep + "/bottom", 77)
    with open(os.path.join(out, name + ".txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    volume(out, "fat12", 1.40625, 255, "-f", "1440")
    volume(out, "fat16", 32, 255, "-T", "65536", "-h", "64", "-s", "32", "-c", "4")
    # mtools cannot put a name of more entries than a cluster holds, 16 here, into a full directory.
    volume(out, "fat32", 64, 190, "-F")
    volume(out, "fat32k", 300, 255, "-F", "-M", "4096", "-T", "76800", "-h", "64", "-s", "32", "-c", "1")


if __name__ == "__main__":
    main()
