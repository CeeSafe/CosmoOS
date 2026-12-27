#!/usr/bin/env python3
"""Prove that a program lost, or got back, bits of PSTATE that it should not
(SEC-17; docs/audit/2026-12-25-spec-control-report.md).

    spec-bits-probe.py [--old dit|return] [--tree REV]

One release boot (`make test-platforms`' rndr, a Neoverse V1) runs
tests/linux/lxspec.c. AArch64 only: x86-64 keeps no such bit in its flags.
  fixed         it passes.
  --old dit     a signal takes PSTATE.DIT away from the program.
  --old return  a program asks in a signal's handler that its loads do not
                run ahead of its stores, and the handler's return undoes it.

--old puts back how the registers came back to a program, in a throwaway
worktree. The logs stay under out/spec-bits-probe/<mode>. Exit 0 when the mode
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
OLD = {
    "dit": ("kernel/arch/aarch64/user.c", "aarch64_spec_user_bits(thread_current()->spec)",
            "(aarch64_spec_user_bits(thread_current()->spec) & ~(1ull << 24))"),
    "return": ("kernel/arch/aarch64/user.c", "aarch64_spec_user_bits(thread_current()->spec)",
               "aarch64_spec_user_bits(0)"),
}
SAYS = {
    "fixed": r"^lxspec: a signal leaves DIT as it was$[\s\S]*^lxspec: ok$",
    "dit": r"^lxspec: FAIL dit\(\) == DIT && \(pstate\(\) & DIT\)",
    "return": r"^lxspec: FAIL ssbs\(\) == 0 ",
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", choices=sorted(OLD))
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = a.old or "fixed"
    work = ROOT / "out" / "spec-bits-probe" / mode
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tree = Path(tempfile.mkdtemp(prefix=f"sb-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            name, new, old = OLD[a.old]
            text = (tree / name).read_text()
            if text.count(new) != 1:
                sys.exit(f"{name}: anchor not found exactly once: {new!r}")
            (tree / name).write_text(text.replace(new, old))
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", "ARCH=aarch64", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, check=True)
            stamp = (tree / "out/aarch64-release/gen/signing.stamp").read_text()
            key = re.search(r"^MODSIGN_KEY=(.*)$", stamp, re.M).group(1)    # the one the build signed with
            subprocess.run([sys.executable, str(tree / "tests/boot/platform_test.py"), "--variants", "rndr", "--image",
                            str(tree / "out/aarch64-release/cosmoos.img"), "--workdir", str(work / "boot"), "--key", str(key)],
                           stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, timeout=900)
        text = "".join(p.read_text(errors="replace") for p in sorted((work / "boot").rglob("*.log"))).replace("\r", "")
        said = re.findall(r"^lxspec: (?:FAIL.*|ok)$", text, re.M)
        good = bool(re.search(SAYS[mode], text, re.M)) and (mode != "fixed" or not any("FAIL" in s for s in said))
        print(f"PROBE: {'PASS' if good else 'FAIL'} mode={mode}: {'; '.join(said) or 'lxspec said nothing'} ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
