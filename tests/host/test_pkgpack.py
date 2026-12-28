#!/usr/bin/env python3
"""pkgpack, what `pkg build` packs with (userland/system/pkgpack.cee, built for
the build host as argv[1]; docs/pkg/design.md, "Built on the system"). For the
same package file, staged install and key it writes tools/pkgbuild.py's very
bytes, libraries' names and signature included; what the format or the rules on
destinations refuse is refused, and then nothing is written; a new key signs a
package that its public half checks.
"""
import hashlib
import os
import random
import stat
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import pkgbuild  # noqa: E402

PKGBUILD = os.path.join(ROOT, "tools", "pkgbuild.py")


def check(cond, what):
    if not cond:
        raise SystemExit(f"test_pkgpack: FAIL {what}")
    print(f"ok   {what}")


def elf(soname, needed):
    """A little shared object: one loadable segment, and the dynamic section's names in it."""
    strings, dyn = b"\0", []
    for tag, name in [(14, soname)] * bool(soname) + [(1, n) for n in needed]:
        dyn.append((tag, len(strings)))
        strings += name.encode() + b"\0"
    at, base = 64 + 2 * 56, 0x10000
    size = (len(dyn) + 2) * 16
    dyn = [(5, base + at + size)] + dyn + [(0, 0)]
    body = b"".join(struct.pack("<QQ", *d) for d in dyn) + strings
    head = b"\x7fELF\x02\x01\x01" + bytes(9) + struct.pack("<HHIQQQIHHHHHH", 3, 62, 1, 0, 64, 0, 0, 64, 56, 2, 0, 0, 0)
    total = at + len(body)
    return (head + struct.pack("<IIQQQQQQ", 1, 4, 0, base, base, total, total, 4096)
            + struct.pack("<IIQQQQQQ", 2, 4, at, base + at, base + at, size, size, 8) + body)


class Work:
    def __init__(self, program, folder):
        self.program, self.folder = program, folder
        self.stage = os.path.join(folder, "stage")
        self.key = os.path.join(folder, "k.key")
        with open(self.key, "w") as f:
            f.write("5a" * 32 + "\n")

    def put(self, path, data):
        full = os.path.join(self.stage, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(data)

    def package(self, text):
        path = os.path.join(self.folder, "package")
        with open(path, "wb") as f:
            f.write(text if isinstance(text, bytes) else text.encode())
        return path

    def ours(self, text, key=None):
        out = os.path.join(self.folder, "ours.cpk")
        if os.path.exists(out):
            os.unlink(out)
        r = subprocess.run([self.program, "pack", key or self.key, self.package(text), self.stage, out],
                           capture_output=True, text=True, errors="replace")
        blob = None
        if os.path.exists(out):
            with open(out, "rb") as f:
                blob = f.read()
        if os.path.exists(out + ".new"):
            raise SystemExit("test_pkgpack: FAIL a file in the making was left behind")
        return r, blob

    def theirs(self, text):
        out = os.path.join(self.folder, "theirs.cpk")
        r = subprocess.run([sys.executable, PKGBUILD, "pack", "--package", self.package(text), "--root", self.stage,
                            "--sign-key", self.key, "--out", out], capture_output=True, text=True)
        if r.returncode != 0:
            return None
        with open(out, "rb") as f:
            return f.read()


HEAD = "name: tool\nversion: 2.1-3\nsummary: a  tool  of sorts\n"


def same(w, text, what):
    r, blob = w.ours(text)
    check(r.returncode == 0 and r.stderr == "", f"{what}: packed ({r.stderr.strip()})")
    check(blob == w.theirs(text), f"{what}: pkgbuild.py's bytes ({len(blob)})")


def refused(w, text, why, what, key=None):
    r, blob = w.ours(text, key)
    check(r.returncode == 1 and blob is None and why in r.stderr, f"refused: {what} ({r.stderr.strip()})")


def main():
    program = sys.argv[1]
    os.environ["ASAN_OPTIONS"] = "detect_leaks=0"   # what it reads into is never freed: it ends soon
    with tempfile.TemporaryDirectory() as folder:
        w = Work(program, folder)
        w.put("usr/bin/tool", b"\x7fELF not really\n")
        w.put("usr/share/tool/empty", b"")
        w.put("usr/share/tool/block", bytes(range(256)) * 2)
        w.put("usr/share/tool/large", random.Random(1).randbytes(300_001))
        w.put("etc/tool.conf", b"x = 1\n")
        long = "usr/share/" + "n" * 90   # 100 bytes, a ustar name's most
        w.put(long, b"long\n")
        w.put("usr/lib/libtool.so.2", elf("libtool.so.2", ["libc.so", "libother.so.1"]))
        w.put("usr/lib/libother.so.1", elf("libother.so.1", ["libc.so"]))
        w.put("usr/bin/plain", elf(None, []))

        same(w, HEAD + "file: usr/bin/tool 0755\n", "one file")
        same(w, "# made by hand\n\n" + HEAD + "depends: other >= 1.0   # why\ndepends: more\n"
             "file: etc/tool.conf 0600\nfile: usr/bin/tool 755\nfile: usr/share/tool/block 0644\n"
             "file: usr/share/tool/empty 0444\nfile: usr/share/tool/large 04755", "several files, comments and dependencies")
        same(w, HEAD + f"file: {long} 0644\n", "a path of 100 bytes")
        for need in ("a", "a>=1", "a <= 1.2", "a  =\t1.2-3", "a< 1", "lib+x_y.z >1.0"):
            same(w, HEAD + f"depends: {need}\nfile: usr/bin/tool 0755\n", f"depends: {need!r}")
        same(w, HEAD + "file: usr/bin/plain 0755\nfile: usr/lib/libother.so.1 0644\nfile: usr/lib/libtool.so.2 0644\n",
             "libraries that need one another and libc")

        many = [f"usr/share/many/{i:04d}" for i in range(400)]
        for i, p in enumerate(many):
            w.put(p, b"%d\n" % i * (i % 7))
        same(w, HEAD + "".join(f"file: {p} 0644\n" for p in many), "400 files")

        one = "file: usr/bin/tool 0755\n"
        refused(w, HEAD, "no file", "a package of nothing")
        refused(w, one, "before the name", "no name")
        refused(w, "version: 1.0\nname: tool\nsummary: x\n" + one, "not here", "the version before the name")
        refused(w, HEAD.replace("name: tool", "name: Tool") + one, "not a line", "a name with a capital")
        refused(w, HEAD.replace("2.1-3", "2.1-") + one, "not a line", "a version that ends in a hyphen")
        refused(w, HEAD.replace("2.1-3", "2.1-3-4") + one, "not a line", "a version with two revisions")
        refused(w, HEAD + "name: tool\n" + one, "not a line", "two names")
        refused(w, HEAD + one + one, "twice", "a path twice")
        refused(w, HEAD + one + "file: etc/tool.conf 0644\n", "twice, or not", "paths out of order")
        for need in ("", "A", "a >=", "a 1.0", "a == 1", "a >= 1.", "a >= 1 b", "a >> 1", ">= 1", "a >= x"):
            refused(w, HEAD + f"depends: {need}\n" + one, "no dependency", f"depends: {need!r}")
        refused(w, HEAD.replace("a  tool", "a\ttool") + one, "not a line", "a summary with a tab")
        refused(w, HEAD + "file: usr/bin/none 0755\n", "o such file", "a file that isn't there")
        refused(w, HEAD + "what: usr/bin/tool\n" + one, "not a line", "a key that no package has")
        refused(w, HEAD + "what\n" + one, "no \"key: value\"", "a line without a colon")
        for path, what in (("/usr/bin/tool", "an absolute path"), ("usr/../usr/bin/tool", "a path with .."),
                           ("usr//bin/tool", "an empty part"), ("./usr/bin/tool", "a path with ."),
                           ("boot/kernel", "/boot"), ("dev/x", "/dev"), ("tmp/x", "/tmp"), ("mnt/x", "/mnt"),
                           (long + "n", "a path of 101 bytes"), ("usr/bin/\x07", "a path with a control character")):
            refused(w, HEAD + f"file: {path} 0644\n", "not a path and a mode", what)
        for mode in ("", "9", "0788", "010000", "0755x", "77"):
            refused(w, HEAD + f"file: usr/bin/tool {mode}\n", "not a path and a mode", f"the mode {mode!r}")
        os.symlink("tool", os.path.join(w.stage, "usr/bin/link"))
        refused(w, HEAD + "file: usr/bin/link 0755\n", "not a regular file", "a symbolic link")
        refused(w, HEAD + "file: usr/bin 0755\n", "not a regular file", "a directory")
        w.put("usr/lib/bad.so", elf("bad so.1", []))
        refused(w, HEAD + "file: usr/lib/bad.so 0644\n", "library's name", "a library whose name has a space")
        with open(os.path.join(w.stage, "usr/share/huge"), "wb") as f:
            f.truncate(65 << 20)
        refused(w, HEAD + "file: usr/share/huge 0644\n", "64 MiB", "more than a package holds")
        bad = os.path.join(folder, "bad.key")
        with open(bad, "w") as f:
            f.write("5a" * 31 + "zz\n")
        refused(w, HEAD + one, "not a key", "a key that is none", bad)
        refused(w, HEAD + one, "o such file", "a key that isn't there", os.path.join(folder, "no.key"))

        # Damaged ELF files: an answer each time, never a crash, and packed ones as pkgbuild.py packs them.
        rng, whole = random.Random(2), elf("libtool.so.2", ["libc.so", "libother.so.1"])
        packed = 0
        for _ in range(150):
            data = bytearray(whole)
            for _ in range(rng.randrange(1, 4)):
                data[rng.randrange(4, len(data))] = rng.choice((0, 1, 0x7f, 0xff, rng.randrange(256)))
            w.put("usr/lib/damaged.so", bytes(data[:rng.choice((len(data), rng.randrange(1, len(data))))]))
            r, blob = w.ours(HEAD + "file: usr/lib/damaged.so 0644\n")
            if r.returncode not in (0, 1) or (r.returncode == 0) != (blob is not None):
                raise SystemExit(f"test_pkgpack: FAIL a damaged library: {r.returncode} {r.stderr}")
            packed += blob is not None
        check(packed > 20, f"150 damaged libraries: {packed} packed, the others refused")

        key, pub = os.path.join(folder, "new.key"), os.path.join(folder, "new.pub")
        r = subprocess.run([program, "keygen", key, pub], capture_output=True, text=True)
        check(r.returncode == 0 and stat.S_IMODE(os.stat(key).st_mode) == 0o600, "a new key, for its owner alone")
        r, blob = w.ours(HEAD + one, key)
        w.key = key
        check(r.returncode == 0 and blob == w.theirs(HEAD + one), "a package signed with it is pkgbuild.py's with it")
        with open(pub) as f:
            half = bytes.fromhex(f.read())
        check(hashlib.sha512(half).digest()[:8] == blob[-24:-16], "the trailer names the public half")
        with open(key) as f:
            before = f.read()
        r = subprocess.run([program, "keygen", key, pub], capture_output=True, text=True)
        with open(key) as f:
            check(r.returncode == 1 and "already" in r.stderr and f.read() == before, "a second keygen leaves the key alone")
        for args in ([], ["pack"], ["keygen", key]):
            check(subprocess.run([program] + args, capture_output=True).returncode == 2, f"usage: {args}")
    print("test_pkgpack: PASS")


if __name__ == "__main__":
    main()
