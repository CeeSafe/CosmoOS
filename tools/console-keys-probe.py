#!/usr/bin/env python3
"""Prove DRV-19 and DRV-36: `clear` erased nothing on the machine's own
screen, and a keyboard's arrows sent nothing
(docs/audit/2026-12-24-console-keys-report.md).

    console-keys-probe.py [--old] [--arch x86_64|aarch64] [--tree REV] [--fix REV]

A release image is booted with a virtio-gpu and a USB keyboard. A command
prints two lines and `clear` runs; the screen is read back from QEMU's
screendump. Then a program that takes three bytes from the terminal waits
while Up is pressed on the keyboard, and "end" comes over the serial port.
  fixed  the screen holds the prompt alone, and the program had ESC [ A.
  --old  the tree before the fix: the two lines are still there, and the
         program had "end".

The build is in a throwaway worktree; the boot's log and the screen stay
under out/console-keys-probe/<arch>-<mode>. Exit 0 when the mode shows what it
should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = "console: the machine's screen and keyboard are a terminal"
sys.path.insert(0, str(ROOT / "tests" / "boot"))
import display_test as dt  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    rev = a.tree
    if a.old:
        rev = a.fix or subprocess.check_output(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT}", a.tree],
            text=True).strip()
        if not rev:
            sys.exit(f"no commit '{SUBJECT}' reachable from {a.tree}; name it with --fix")
        rev += "^"
    work = ROOT / "out" / "console-keys-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"ckp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), rev], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "image"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, check=True)
        image = work / "cosmoos.img"
        shutil.copy(tree / "out" / f"{a.arch}-release" / "cosmoos.img", image)
        os.environ["QEMU_ARCH"] = a.arch
        rows, sent = look(str(image), str(work))
        good = (rows == 1 and sent == "1b5b41") if not a.old else (rows > 2 and sent == "656e64")
        print(f"PROBE: {'PASS' if good else 'FAIL'} arch={a.arch} mode={mode}: {rows} row(s) with text after `clear`, "
              f"the three bytes are {sent} ({work})")
        return 0 if good else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


def look(image, work):
    """The rows with text on the screen after `clear`, and in hexadecimal the
    three bytes a program reads."""
    w, h = 1280, 800
    face, sock, shot = dt.load_face(), os.path.join(work, "qmp.sock"), os.path.join(work, "screen.ppm")
    b = dt.Boot("keys", image, work, {"QEMU_DISPLAY": "virtio", "QEMU_GPU_SIZE": f"{w}x{h}", "QEMU_QMP": sock}, 600.0)
    try:
        b.wait_prompt("the first prompt")
        scale = dt.cell_scale(b.text(), w, h)
        b.run("echo one; echo two")
        b.run("clear")
        dt.screen_until(sock, shot, face, w, h, scale, lambda ls: not any(ls[1:]), budget=10.0)
        rows = sum(1 for ln in dt.screen(sock, shot, face, w, h, scale) if ln)
        at = b.mark()
        b.type("busybox sh -c \"stty -icanon -echo min 1; dd bs=1 count=3 2>/dev/null | hexdump -C; stty icanon echo\"")
        time.sleep(3)
        dt.press(sock, "up")
        time.sleep(1)
        b.type("end")
        b.wait_text(b"\n00000003", at, "the three bytes")
        sent = "".join(re.findall(r"^00000000 ((?: [0-9a-f]{2}){3})", b.text(), re.M)[-1].split())
        b.wait_prompt("the last prompt")
        b.finish()
        return rows, sent
    except BaseException:
        b.kill()
        raise


if __name__ == "__main__":
    sys.exit(main())
