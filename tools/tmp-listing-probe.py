#!/usr/bin/env python3
"""Prove that a listing of /tmp missed files when some were removed
(docs/audit/2026-12-26-tmp-listing-report.md).

    tmp-listing-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                         [--tree REV]

One debug boot of `make test`, whose `lxcalls` renames 300 files in /tmp while it
lists them, 500 bytes of names at a time, and then removes them the same way:
  fixed  each is told once, and the directory is empty at the end.
  --old  a position is an index again: lxcalls's `list` fails, and only that part.

The boot runs in a throwaway worktree; its log stays under
out/tmp-listing-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "kernel-services/vfs/ramfs.cee"
# The position counted along the list again, and a renamed entry last in it.
OLD = [
    ("""    let at = Ptr.toBorrowMut(pos);
""", """    let at = Ptr.toBorrowMut(pos);
    var i: u64 = 0;
"""),
    ("""        if (entry.at < *at) {
            continue;
""", """        if (i + 2 < *at) {
            i += 1;
            continue;
"""),
    ("""        *at = entry.at + 1;
""", """        i += 1;
        *at = i + 2;
"""),
    ("""    if (odir != ndir) {
        List.remove(linkOf(e));
""", """    if (odir == ndir) {
        List.remove(linkOf(e));
        List.pushBack(entriesOf(nodeOf(ndir)), linkOf(e));
    }
    if (odir != ndir) {
        List.remove(linkOf(e));
"""),
]


def take_back(tree: Path) -> None:
    source = tree / SOURCE
    text = source.read_text()
    for new, old in OLD:
        if text.count(new) != 1:
            sys.exit(f"{SOURCE} has changed: the probe no longer knows where its listing is")
        text = text.replace(new, old)
    source.write_text(text)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "tmp-listing-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"tlp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            take_back(tree)
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        parts = re.findall(r"^lxcalls: (\w+) ok\s*$", said, re.M)
        wrong = re.findall(r"^lxcalls: FAIL (.+?)\s*$", said, re.M)
        missed = bool(wrong) and all("lxcalls.dir" in w for w in wrong)
        ok = "names" in parts and "wait" in parts and ("list" not in parts and missed if a.old else
                                                       "list" in parts and not wrong)
        seen = "; ".join(wrong) or ("ok: " + ", ".join(parts) if parts else f"no verdict (see {work / 'run.log'})")
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
