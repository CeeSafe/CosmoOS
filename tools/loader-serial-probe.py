#!/usr/bin/env python3
"""Prove why a boot could lose every line of the loader: the firmware took the byte it tests its port with
(docs/audit/2026-12-24-loader-serial-report.md).

    loader-serial-probe.py [--old]

The loader puts COM1 in loopback, writes a byte and reads it back. The firmware looks for typing
on the same port from a timer; one that runs between the two takes the byte. The port then
counted as absent and stayed in loopback, where the firmware's own console lost what it wrote.

One x86-64 loader that sets its console up 300,000 times and counts the ports it did not find.
  fixed  none.
  --old  the set-up as it was: some.

It needs QEMU and the firmware image, and no kernel. The loader is built in a throwaway
worktree; the log stays under out/loader-serial-probe/<mode>. Exit 0 when the mode shows
what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CALLS = 300000
HELD = "    UINTN level = g_bs->RaiseTPL(16);\n"
LET_GO = "    g_bs->RestoreTPL(level);\n"
LOOP = """
extern bool arch_serial_present(void);
void probe_serial(void);
void probe_serial(void)
{
    unsigned lost = 0;
    lputs("probe: starting\\n");
    for (unsigned n = 0; n < CALLS; n++) {
        console_init();
        lost += !arch_serial_present();
    }
    lprintf("probe: CALLS times, %u without the port\\n", lost);
    for (;;)
        ;
}
""".replace("CALLS", str(CALLS))


def edit(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if text.count(old) != 1:
        sys.exit(f"{path.name}: the text this probe changes is not there once: {old!r}")
    path.write_text(text.replace(old, new))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "loader-serial-probe" / mode
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"lserial-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        console = tree / "boot" / "uefi" / "console.c"
        if a.old:
            edit(console, HELD, "")
            edit(console, LET_GO, "")
        console.write_text(console.read_text() + LOOP)
        banner = '    lprintf("\\n%s v%u\\n", LOADER_NAME, LOADER_VERSION);\n'
        edit(tree / "boot" / "uefi" / "main.c", banner, banner + "    extern void probe_serial(void);\n    probe_serial();\n")
        loader = tree / "out" / "x86_64-release" / "boot" / "BOOTX64.EFI"
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", "ARCH=x86_64", "BUILD=release", str(loader)],
                           stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=1200)
        nothing = work / "nothing"
        nothing.write_bytes(bytes(512))
        image = work / "loader.img"
        subprocess.run([str(tree / "scripts" / "mkimage.sh"), str(image), str(loader)] + [str(nothing)] * 4, check=True,
                       stdout=subprocess.DEVNULL, env=dict(os.environ, ARCH="x86_64"))
        run = work / "run"
        shutil.rmtree(run, ignore_errors=True)
        run.mkdir()
        boot = subprocess.Popen([str(tree / "scripts" / "qemu-run.sh"), str(image)], cwd=run, stdin=subprocess.DEVNULL,
                                stdout=(work / "boot.log").open("wb"), stderr=subprocess.STDOUT, start_new_session=True,
                                env=dict(os.environ, QEMU_ARCH="x86_64", QEMU_DISKS="boot", QEMU_SMP="1",
                                         QEMU_VCON=str(run / "vcon.log")))
        try:
            boot.wait(timeout=30)
        except subprocess.TimeoutExpired:
            os.killpg(boot.pid, 9)
            boot.wait()
        said = (work / "boot.log").read_text(errors="replace")
        started = "probe: starting" in said
        ended = re.search(r"probe: (\d+) times, (\d+) without the port", said)
        ok = ended is not None and int(ended.group(1)) == CALLS and (int(ended.group(2)) > 0) == a.old
        seen = ended.group(0) if ended else "started, and did not end" if started else "it did not start"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={mode}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
