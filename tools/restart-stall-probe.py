#!/usr/bin/env python3
"""Prove that a boot test survives a firmware that never comes back from a
restart (docs/testing/flakes.md, "firmware handover"; backlog TEST-21).

    restart-stall-probe.py [--old] [--image IMG] [--workdir DIR]

The stall itself comes once in some hundred restarts, so this makes its like:
an x86-64 image boots under tests/boot/install_test.Boot, the console shell
says `reboot`, and the moment the kernel has written its last line QEMU is
told to stop the machine. The log then ends as the sightings' do.
  fixed  after 30 s the watch resets the machine, and the second kernel boots
         to its prompt.
  --old  without the watch nothing comes, for as long as this waits (60 s).

IMG is out/x86_64-release/cosmoos.img by default (`make ARCH=x86_64
BUILD=release image`). Exit 0 when the mode shows what it should, else 1.
"""
import argparse
import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "boot"))
import firmware_stall  # noqa: E402
import install_test  # noqa: E402


def stop_machine(path):
    s = socket.socket(socket.AF_UNIX)
    s.connect(path)
    f = s.makefile("rw")
    f.readline()
    for cmd in ("qmp_capabilities", "stop"):
        f.write(json.dumps({"execute": cmd}) + "\n")
        f.flush()
        while "return" not in f.readline():
            pass
    s.close()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--image", default=str(ROOT / "out" / "x86_64-release" / "cosmoos.img"))
    ap.add_argument("--workdir")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = a.workdir or tempfile.mkdtemp(prefix=f"restart-stall-{mode}-")
    if a.old:
        install_test.Boot._watch_restarts = lambda *args, **kwargs: None
    b = install_test.Boot("probe", a.image, work, {"QEMU_ARCH": "x86_64", "QEMU_DISKS": "boot", "QEMU_REBOOT": "1"}, 120)
    try:
        b.wait_prompt("the first prompt")
        b.type("reboot")
        at = b.wait_text(firmware_stall.RESTART, 0, "the kernel's last line")
        stop_machine(b.qmp_path)
        stopped = time.monotonic()
        came = None
        while came is None and time.monotonic() - stopped < (60 if a.old else 110):
            with b.lock:
                if b.buf.find(firmware_stall.BANNER, at) >= 0 and b.buf.count(install_test.PROMPT) > b.prompts_seen:
                    came = time.monotonic() - stopped
            time.sleep(0.2)
    finally:
        b.kill()
    good = (came is None) if a.old else (came is not None and came >= firmware_stall.HANDOVER_S)
    seen = "the machine never came back" if came is None else f"the second boot's prompt came after {came:.0f} s"
    print(f"PROBE: {'PASS' if good else 'FAIL'} mode={mode}: {seen} ({work})")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
