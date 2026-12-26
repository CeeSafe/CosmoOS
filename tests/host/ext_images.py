#!/usr/bin/env python3
"""ext_images.py - ext2, ext3 and ext4 volumes for tests/host/test_ext.c, tests/fuzz/fuzz_ext.c and tests/linux/lxext.c.

    ext_images.py OUTDIR           unpack the volumes
    ext_images.py --seeds HEADER   the small ones, as C
    ext_images.py --make           make them all again, with e2fsprogs

Linux's own tools (mke2fs, e2fsck and debugfs) made the volumes. A machine that builds CosmoOS need not have those, so
the volumes are kept in ext_volumes.xz, packed: a sector of zeros or of a file's contents (content) takes no place there.

Each NAME.img has a NAME.txt beside it, a line for each thing on it: "d PATH", "f SIZE SEED PATH", "h SIZE SEED PATH"
for a file with a hole at every other 4 KiB, "m SIZE PATH" for one whose every 4 KiB begins with a journal's mark, "l
LENGTH PATH" for a link, "p PATH" for a pipe, "n PATH" for a device. A file's bytes follow from its size and seed
(content), a link's from its length.

The volumes that end in -journal were changed after they were made, and the changes are in the journal alone, as a
machine that lost its power leaves them: the text says what is there once they count. The small ones, which begin with
tiny, are for the tests that damage them.
"""

import functools
import lzma
import os
import shutil
import struct
import subprocess
import sys
import tempfile

from fat_images import content

ENV = dict(os.environ, LC_ALL="C.UTF-8", TZ="UTC", MKE2FS_CONFIG="/dev/null", E2FSPROGS_FAKE_TIME="1700000000",
           PATH=os.environ.get("PATH", "") + ":/usr/sbin:/sbin:/opt/homebrew/opt/e2fsprogs/sbin:/usr/local/opt/e2fsprogs/sbin")
WHEN = 1700000000
HOLE = 4096


def run(*args, ok=(0,)):
    r = subprocess.run(args, env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode not in ok:
        sys.exit("ext_images.py: %s: %d\n%s" % (" ".join(args), r.returncode, r.stdout.decode(errors="replace")))
    return r.stdout.decode(errors="replace")


def debugfs(img, commands):
    """Runs debugfs's commands; it answers 0 whatever became of them, so what it says is looked at."""
    with tempfile.NamedTemporaryFile("w") as f:
        f.write("\n".join(commands) + "\n")
        f.flush()
        said = run("debugfs", "-w", "-f", f.name, img)
    bad = [s for s in said.splitlines() if s and not s.startswith(("debugfs", "Allocated", "Journal", "Setting csum"))]
    if bad:
        sys.exit("ext_images.py: debugfs %s: %s" % (img, "; ".join(bad[:5])))


def holed(size, seed):
    data = bytearray(content(size, seed))
    for at in range(HOLE, size, 2 * HOLE):
        data[at:at + HOLE] = bytes(min(HOLE, size - at))
    return bytes(data)


class Tree:
    """Files under a directory, and the lines that say what they are."""

    def __init__(self, top):
        self.top, self.lines, self.seed = top, [], 1

    def mkdir(self, path):
        os.mkdir(self.top + path, 0o755)
        self.lines.append("d " + path)

    def put(self, path, size):
        with open(self.top + path, "wb") as f:
            f.write(content(size, self.seed))
        self.lines.append("f %d %d %s" % (size, self.seed, path))
        self.seed += 1

    def holes(self, path, size):
        data = holed(size, self.seed)
        with open(self.top + path, "wb") as f:
            for at in range(0, size, 2 * HOLE):
                f.seek(at)
                f.write(data[at:at + HOLE])
            f.truncate(size)
        self.lines.append("h %d %d %s" % (size, self.seed, path))
        self.seed += 1

    def link(self, path, length):
        os.symlink(link_text(length), self.top + path)
        self.lines.append("l %d %s" % (length, path))

    def settle(self):
        """Every time the same."""
        for where, dirs, files in os.walk(self.top, topdown=False):
            for name in dirs + files:
                os.utime(os.path.join(where, name), (WHEN, WHEN), follow_symlinks=False)
        os.utime(self.top, (WHEN, WHEN))


def link_text(length):
    return "".join(chr(97 + i % 26) if i % 11 else "/" for i in range(1, length + 1))


def fill(t, big, many):
    t.put("/empty", 0)
    t.put("/one", 1)
    t.put("/page", 4096)
    t.put("/page and one", 4097)
    t.put("/big", big)
    t.holes("/holes", 1200000)
    t.put("/" + "n" * 255, 9)
    t.put("/\u0645\u0644\u0641 \u65e5\u672c\u8a9e \u00e9t\u00e9", 1234)
    t.link("/short", 59)
    t.link("/sixty", 60)
    t.link("/long", 1000)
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


def volume(out, name, megabytes, *options, big=5000001, many=1200):
    img = os.path.join(out, name + ".img")
    with tempfile.TemporaryDirectory() as top:
        t = Tree(top)
        fill(t, big, many)
        t.settle()
        with open(img, "wb") as f:
            f.truncate(megabytes << 20)
        run("mke2fs", "-q", "-F", "-U", "12345678-1234-1234-1234-123456789abc", "-E",
            "hash_seed=12345678-1234-1234-1234-123456789abc,lazy_itable_init=0", "-L", "TESTVOLUME", *options,
            "-d", top, img)
    debugfs(img, ["mknod disk b 8 1", "mknod terminal c 4 1", "sif disk mode 060640", "sif terminal mode 020620"])
    t.lines += ["n /disk", "n /terminal"]
    # Large directories get their index, which mke2fs leaves out.
    run("e2fsck", "-fyD", img, ok=(0, 1))
    write(out, name, t.lines)
    return t.lines


def write(out, name, lines):
    with open(os.path.join(out, name + ".txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def blocks_of(img, size):
    with open(img, "rb") as f:
        while True:
            b = f.read(size)
            if not b:
                return
            yield b


def unfinished(out, base, block, lines, *how):
    """BASE-journal: two rounds of changes to BASE, each a transaction in its journal, and a third that is not whole."""
    img = os.path.join(out, base + "-journal.img")
    shutil.copyfile(os.path.join(out, base + ".img"), img)
    lines = list(lines)
    with tempfile.TemporaryDirectory() as top:
        stages = [img]
        script = ["jo " + " ".join(how)]

        def stage(n, commands, gone=()):
            after = os.path.join(top, "stage%d" % n)
            shutil.copyfile(stages[-1], after)
            debugfs(after, commands)
            run("e2fsck", "-fy", after, ok=(0, 1))
            numbers, data = [], bytearray()
            for i, (a, b) in enumerate(zip(blocks_of(stages[-1], block), blocks_of(after, block))):
                if a != b:
                    numbers.append(i)
                    data += b
            with open(os.path.join(top, "data%d" % n), "wb") as f:
                f.write(data)
            stages.append(after)
            return numbers, os.path.join(top, "data%d" % n)

        def add(path, size, seed):
            source = os.path.join(top, "source%d" % seed)
            with open(source, "wb") as f:
                f.write(content(size, seed))
            return "write %s %s" % (source, path)

        # The first: a new directory with a file whose blocks begin with the journal's own mark, and one file less.
        marked = os.path.join(top, "marked")
        with open(marked, "wb") as f:
            for i in range(40):
                f.write(bytes.fromhex("c03b3998") + content(block - 4, 7))
        numbers, data = stage(1, ["mkdir /new", "cd /new", add("late", 70000, 900), "write %s marked" % marked,
                                  "cd /", "rm page"])
        lines = [s for s in lines if not s.endswith(" /page")]
        lines += ["d /new", "f 70000 900 /new/late", "m %d /new/marked" % (40 * block)]
        script.append("jw -b %s %s" % (",".join(map(str, numbers)), data))
        # The second: that file changes again, and another goes, whose blocks the journal gives up.
        numbers, data = stage(2, ["cd /new", "rm late", add("later", 30000, 901)])
        lines = [s for s in lines if not s.endswith("/new/late")] + ["f 30000 901 /new/later"]
        script.append("jw -b %s %s" % (",".join(map(str, numbers)), data))
        # A block written and then given up: what the journal has of it does not count.
        big = [int(s) for s in run("debugfs", "-R", "blocks /big", img).split() if s.isdigit()][100:103]
        zeros = os.path.join(top, "zeros")
        with open(zeros, "wb") as f:
            f.write(bytes(block * 3))
        given = ",".join(map(str, big))
        script.append("jw -b %s %s" % (given, zeros))
        script.append("jw -r %s" % given)
        # And one whose end was never written.
        script.append("jw -c -b %s %s" % (given, zeros))
        script.append("jc")
        debugfs(img, script)
    write(out, base + "-journal", lines)


def tiny(out):
    """Volumes of a few files, one of each kind; `circle` has a directory below itself, and whose `..` is below it too, and one whose `..` is a file."""
    with tempfile.TemporaryDirectory() as top:
        t = Tree(top)
        t.mkdir("/d")
        t.mkdir("/d/e")
        t.put("/d/e/f", 700)
        t.put("/a", 1500)
        t.holes("/holes", 9000)
        t.link("/short", 20)
        t.link("/long", 200)
        t.settle()
        for name, options in (("tiny2", ["-O", "none,filetype"]),
                              ("tiny3", ["-O", "none,filetype,has_journal", "-J", "size=1"]),
                              ("tiny4", ["-I", "256", "-O", "none,filetype,has_journal,extent,64bit,meta_bg,metadata_csum",
                                         "-J", "size=1"])):
            img = os.path.join(out, name + ".img")
            with open(img, "wb") as f:
                f.truncate(4 << 20)
            run("mke2fs", "-q", "-F", "-b", "1024", "-N", "32", "-m", "0", "-U", "12345678-1234-1234-1234-123456789abc",
                "-E", "hash_seed=12345678-1234-1234-1234-123456789abc,lazy_itable_init=0", *options, "-d", top, img)
            debugfs(img, ["mknod n b 8 1", "rmdir lost+found"])
            if name == "tiny2":
                continue
            # The journal says that the directory /d/e is as it was, but with another name in it.
            at = int(run("debugfs", "-R", "blocks /d/e", img).split()[-1])
            with open(img, "rb") as f:
                f.seek(at * 1024)
                block = f.read(1024).replace(b"\1\1f\0", b"\1\1g\0")
            data = os.path.join(out, "data")
            with open(data, "wb") as f:
                f.write(block)
            debugfs(img, ["jo -c" if name == "tiny4" else "jo", "jw -b %d %s" % (at, data), "jw -r 1500",
                          "jw -b 1500 %s" % data, "jc"])
            os.remove(data)
        circle = os.path.join(out, "circle.img")
        shutil.copyfile(os.path.join(out, "tiny2.img"), circle)
        debugfs(circle, ["cd /d", "unlink ..", "ln /d/e ..", "cd /d/e", "ln /d below", "ln /d/e self",
                         "mkdir odd", "cd odd", "unlink ..", "ln /a .."])


PACKED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ext_volumes.xz")
SECTOR = 512
ZEROS, BYTES, FILE = range(3)   # what a run of sectors is: zeros, bytes kept here, or a file's contents from an offset on


def pack(img):
    """The volume's runs, each its kind, length, seed and offset, and the bytes of its BYTES runs."""
    known = {}
    for seed in list(range(1, 12)) + [900, 901]:
        c = stream(seed)
        for at in range(0, len(c), SECTOR):
            known.setdefault(c[at:at + SECTOR], (seed, at))
    runs, data = [], bytearray()
    for b in blocks_of(img, SECTOR):
        kind, seed, at = BYTES, 0, 0
        if not any(b):
            kind = ZEROS
        elif b in known:
            kind, (seed, at) = FILE, known[b]
        else:
            data += b
        if runs and runs[-1][0] == kind and (kind != FILE or (runs[-1][2], runs[-1][3] + runs[-1][1] * SECTOR) == (seed, at)):
            runs[-1][1] += 1
        else:
            runs.append([kind, 1, seed, at])
    return b"".join(struct.pack("<4I", *r) for r in runs), bytes(data)


@functools.lru_cache(None)
def stream(seed):
    return content(5 << 20 if seed < 12 else 128 << 10, seed)


def make(made, packed):
    parts = []
    with tempfile.TemporaryDirectory() as out:
        made(out)
        for name in sorted(n[:-4] for n in os.listdir(out) if n.endswith(".img")):
            text = b""
            if os.path.exists(os.path.join(out, name + ".txt")):
                with open(os.path.join(out, name + ".txt"), "rb") as f:
                    text = f.read()
            for part in (name.encode(), text, *pack(os.path.join(out, name + ".img"))):
                parts.append(struct.pack("<I", len(part)) + part)
        with open(packed, "wb") as f:
            f.write(lzma.compress(b"".join(parts), check=lzma.CHECK_CRC32, preset=9 | lzma.PRESET_EXTREME))
        for name, _, img in volumes(packed):
            with open(os.path.join(out, name + ".img"), "rb") as f:
                if f.read() != img:
                    sys.exit("ext_images.py: %s does not come back as it was" % name)


def volumes(path):
    """Each volume's name, text and image."""
    with open(path, "rb") as f:
        packed = lzma.decompress(f.read())
    at, parts = 0, []
    while at < len(packed):
        n = struct.unpack_from("<I", packed, at)[0]
        parts.append(packed[at + 4:at + 4 + n])
        at += 4 + n
    for name, text, runs, data in zip(*[iter(parts)] * 4):
        img, used = bytearray(), 0
        for kind, n, seed, at in struct.iter_unpack("<4I", runs):
            n *= SECTOR
            if kind == ZEROS:
                img += bytes(n)
            elif kind == FILE:
                img += stream(seed)[at:at + n]
            else:
                img += data[used:used + n]
                used += n
        yield name.decode(), text, img


def seeds(header, packed, wanted):
    """The small volumes' sectors that are not zeros, each after its number, as fuzz_ext.c and lxext.c take them."""
    text = ["/* Generated by tests/host/%s. */" % os.path.basename(sys.argv[0])]
    for name, _, img in volumes(packed):
        if not wanted(name):
            continue
        data = bytearray()
        for lba in range(len(img) // SECTOR):
            b = img[lba * SECTOR:(lba + 1) * SECTOR]
            if any(b):
                data += lba.to_bytes(4, "little") + b
        text.append("static const uint8_t seed_%s[%d] = {" % (name.replace("-", "_"), len(data)))
        text += ["    " + ",".join(map(str, data[at:at + 32])) + "," for at in range(0, len(data), 32)] + ["};"]
    os.makedirs(os.path.dirname(os.path.abspath(header)), exist_ok=True)
    with open(header, "w") as f:
        f.write("\n".join(text) + "\n")


def made(out):
    tiny(out)
    volume(out, "ext2", 24, "-t", "ext2", "-b", "1024", "-I", "128", "-O", "none,filetype,sparse_super", big=3000001)
    three = volume(out, "ext3", 48, "-t", "ext3", "-b", "4096", "-O", "none,filetype,sparse_super,has_journal,large_file",
                   "-J", "size=4")
    features = "none,filetype,sparse_super,has_journal,large_file,huge_file,extent,flex_bg,64bit,metadata_csum,dir_nlink,extra_isize,ext_attr,dir_index,resize_inode"
    four = volume(out, "ext4", 48, "-t", "ext4", "-b", "4096", "-I", "256", "-O", features, "-J", "size=4")
    volume(out, "ext4-1k", 48, "-t", "ext4", "-b", "1024", "-O",
           features.replace(",resize_inode", "").replace("sparse_super", "sparse_super2") + ",meta_bg,metadata_csum_seed", "-J", "size=2")
    volume(out, "ext4-64k", 64, "-t", "ext4", "-b", "65536", "-O", features.replace("has_journal,", ""), many=100)
    unfinished(out, "ext3", 4096, three)
    unfinished(out, "ext4", 4096, four, "-c")



def main(made, packed, wanted):
    if sys.argv[1] == "--make":
        make(made, packed)
    elif sys.argv[1] == "--seeds":
        seeds(sys.argv[2], packed, wanted)
    else:
        os.makedirs(sys.argv[1], exist_ok=True)
        for name, text, img in volumes(packed):
            with open(os.path.join(sys.argv[1], name + ".img"), "wb") as f:
                f.write(img)
            with open(os.path.join(sys.argv[1], name + ".txt"), "wb") as f:
                f.write(text)


if __name__ == "__main__":
    main(made, PACKED, lambda name: name.startswith("tiny") or name == "circle")
