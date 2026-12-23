#!/usr/bin/env python3
"""Prove two Linux calls that said yes and did nothing
(docs/audit/2026-12-23-linux-calls-report.md).

    lx-silent-calls-probe.py [--old] [--arch x86_64|aarch64] [--smp 1]
                             [--tree REV]

  access   faccessat returned 0 for every name that resolved, whatever its
           permissions: `test -x` said yes of any file.
  memory   madvise(MADV_DONTNEED) returned 0 with the old bytes still
           there, so an allocator that counts on zeros gave out dirty
           memory.

One debug boot runs tests/linux/lxcalls.c, whose `names` and `memory`
parts ask for both:
  fixed  both say ok.
  --old  both fail, on those checks.

--old puts the two old answers back in a throwaway worktree. The boot's log
stays under out/lx-silent-calls-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OLD = (
    ("compat/linux/lxname.cee", "        rc = vfs_permission(vn as *vnode, mode);\n",
     "        rc = if (false) vfs_permission(vn as *vnode, mode) else 0;\n"),
    ("compat/linux/lxmem.cee", "    return if (advice == MADV_DONTNEED || advice == MADV_DONTNEED_LOCKED) ",
     "    return if (len == 0 && (advice == MADV_DONTNEED || advice == MADV_DONTNEED_LOCKED)) "),
)
OK = {"names": r"^lxcalls: names ok$", "memory": r"^lxcalls: memory ok$"}
BAD = {"names": r"^lxcalls: FAIL .*NR_faccessat.*-E_ACCES", "memory": r"^lxcalls: FAIL .*all\(p \+ 0x2000, 0x3000, 0\)"}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "lx-silent-calls-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lsp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for name, new, old in OLD if a.old else ():
            text = (tree / name).read_text()
            if text.count(new) != 1:
                sys.exit(f"{name}: anchor not found exactly once: {new.strip()!r}")
            (tree / name).write_text(text.replace(new, old))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        text = ""
        if boot.exists():
            shutil.copy(boot, work)
            text = boot.read_text(errors="replace").replace("\r", "")
        seen = {k: "ok" if re.search(OK[k], text, re.M) else "fails" if re.search(BAD[k], text, re.M) else "not seen"
                for k in OK}
        good = all(v == ("fails" if a.old else "ok") for v in seen.values())
        print(f"PROBE: {'PASS' if good else 'FAIL'} arch={a.arch} mode={mode}: "
              + ", ".join(f"{k} {v}" for k, v in seen.items()) + f" ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
