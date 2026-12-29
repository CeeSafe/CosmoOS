#!/usr/bin/env python3
"""Prove DRV-47: `remove` told a USB hub's worker that it may free the hub, and then
woke it by a queue in the hub (docs/audit/2026-12-28-usb-hub-free-report.md).

    usb-hub-free-probe.py [--old] [--arch x86_64|aarch64] [--smp 4]
                          [--tree REV]

One debug boot of `make test` with the keyboard behind a hub, whose
`usb-hub-unplug` pulls the hub out. In both modes the worker looks for its orders
each millisecond instead of sleeping, as one that is in the middle of a port's change does, and
`remove` waits 50 ms before the last thing that it does with the hub:
  fixed  the hub is still there then.
  --old  the fix is taken back: the worker has freed it.

The boot runs in a throwaway worktree; its log stays under
out/usb-hub-free-probe/<arch>-<mode>. Exit 0 when the mode shows what it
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
# The commits that --old takes back, the newest first.
SUBJECTS = ("usb-hub: a removed hub's worker is told by a completion that it may free the hub",)


def widen(path: Path) -> None:
    """The worker awake, and a pause before `remove`'s last use of the hub, which says whether the hub was there."""
    text = path.read_text()

    def put(old: str, new: str) -> None:
        nonlocal text
        if text.count(old) != 1:
            sys.exit(f"{path}: {text.count(old)} of {old!r}")
        text = text.replace(old, new)

    put("static int submit_status(struct usb_hub *h);\n",
        "static int submit_status(struct usb_hub *h);\nstatic struct usb_hub *probe_freed;\n")
    put("    kfree(h);\n    usb_device_put(udev);\n}\n",
        "    __atomic_store_n(&probe_freed, h, __ATOMIC_RELEASE);\n    kfree(h);\n    usb_device_put(udev);\n}\n")
    text, n = re.subn(r"            wait_event\(&h->work, [^;]*h->changed[^;]*;\n", "            thread_sleep_ms(1);\n", text)
    body = re.search(r"static void hub_remove\(.*?\n}\n", text, re.S)
    if n != 1 or body is None:
        sys.exit(f"{path}: not as expected")
    lines = body.group(0).splitlines(keepends=True)
    lines.insert(-2, """    thread_sleep_ms(50);
    if (__atomic_load_n(&probe_freed, __ATOMIC_ACQUIRE) == h) {
        kerror("usb-hub-probe: the hub was freed under its removal");
        return;
    }
    kinfo("usb-hub-probe: the hub is there");
""")
    path.write_text(text.replace(body.group(0), "".join(lines)))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "usb-hub-free-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"uhp-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for subject in SUBJECTS if a.old else ():
            sha = subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={subject}", a.tree],
                text=True).strip()
            if not sha:
                sys.exit(f"no commit '{subject}' reachable from {a.tree}")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha, "--", "drivers"])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        widen(tree / "drivers" / "usb" / "usb_hub.c")
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "run.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=debug", f"QEMU_SMP={a.smp}", "QEMU_KBD=hub",
                            f"PORTS_CACHE={ROOT / '.cache' / 'ports'}", "test"], stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=3600)
        boot = tree / "out" / f"{a.arch}-debug" / "boot-test.log"
        if boot.exists():
            shutil.copy(boot, work)
        said = boot.read_text(errors="replace") if boot.exists() else ""
        found = re.findall(r"usb-hub-probe: (.*?)\r?$", said, re.M)
        freed = "the hub was freed under its removal"
        unplugged = re.search(r"^SELFTEST: usb-hub-unplug +\.\.\. ok", said, re.M) is not None
        ok = freed in found if a.old else bool(found) and freed not in found and unplugged
        seen = ", ".join(sorted(set(found))) or f"no verdict (see {work / 'run.log'})"
        seen += ", usb-hub-unplug passed" if unplugged else ", usb-hub-unplug did not pass"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode} smp={a.smp}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
