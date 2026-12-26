#!/usr/bin/env python3
"""The TPM 2.0 and /dev/tpm0 (drivers/acpi/tpm.cee; docs/drivers/acpi/testing.md, "test-tpm").

    tpm_test.py --image cosmoos.img --workdir DIR [--timeout S]

swtpm is the chip, a program that is a whole TPM 2.0, and QEMU's devices are the ways to it.
The image is booted once for each: on x86-64 the command buffers (tpm-crb) and the FIFO
(tpm-tis), on ARM64 the FIFO (tpm-tis-device), whose place only the firmware's DSDT says.

  1. the kernel finds the chip and names its maker;
  2. lxtpm (tests/linux/lxtpm.c), a Linux program, talks to it;
  3. what it did is summed here: register 16 after an extension is SHA-256 of what it was
     and what it was given, and the chip's hash of 1024 bytes is hashlib's.
Then once with no chip: no line, and no /dev/tpm0.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from install_test import Boot, Fail, need, EXIT_SUCCESS  # noqa: E402

WAYS = {"x86_64": {"tpm-crb": "command buffers", "tpm-tis": "FIFO"}, "aarch64": {"tpm-tis-device": "FIFO"}}


class Chip:
    """A swtpm for one boot: its state in a directory, its control socket at a path short enough for one."""

    def __init__(self, work, name):
        self.dir = tempfile.mkdtemp(prefix="ctpm")
        self.socket = os.path.join(self.dir, "s")
        state = os.path.join(work, f"{name}-state")
        os.makedirs(state, exist_ok=True)
        self.proc = subprocess.Popen(
            ["swtpm", "socket", "--tpm2", "--tpmstate", f"dir={state}", "--ctrl", f"type=unixio,path={self.socket}",
             "--log", f"file={os.path.join(work, name + '-swtpm.log')},level=5"], stdin=subprocess.DEVNULL)

    def options(self, device):
        return (f"-chardev socket,id=chrtpm,path={self.socket} -tpmdev emulator,id=tpm0,chardev=chrtpm "
                f"-device {device},tpmdev=tpm0")

    def end(self):
        self.proc.terminate()
        self.proc.wait()
        shutil.rmtree(self.dir, ignore_errors=True)


def boot(work, image, name, extra, timeout, script):
    copy = os.path.join(work, f"{name}.img")
    shutil.copyfile(image, copy)
    b = Boot(name, copy, work, {"QEMU_EXTRA": (os.environ.get("QEMU_EXTRA", "") + " " + extra).strip()}, timeout)
    try:
        b.wait_prompt("the first prompt")
        script(b)
        for bad in ("KERNEL PANIC", "KASSERT", "page fault in kernel"):
            if bad in b.text():
                raise Fail(f"the log has '{bad}'")
        rc = b.finish("poweroff")
        if rc != EXIT_SUCCESS:
            raise Fail(f"QEMU exit code {rc}, expected {EXIT_SUCCESS}")
    except BaseException:
        b.kill()
        raise
    os.unlink(copy)


def with_chip(way):
    def script(b):
        maker = need(b.text(), rf"^\[ INFO\] tpm: a TPM 2\.0 by (\S+), {way}\r?$", "the kernel's line").group(1)
        if maker != "IBM":   # swtpm's
            raise Fail(f"the maker is {maker!r}")
        out = b.status("/boot/tests/linux/lxtpm", "lxtpm-status")
        need(out, r"^lxtpm-status=0$", "lxtpm")
        for part in ("once", "wrong", "pieces"):
            need(out, rf"^lxtpm: {part} ok$", part)
        before, given, after, summed = (bytes.fromhex(need(out, rf"^lxtpm: {what} ([0-9a-f]{{64}})$", what).group(1))
                                        for what in ("before", "with", "after", "hash"))
        if hashlib.sha256(before + given).digest() != after:
            raise Fail("extend: the register is not SHA-256 of what it was and what it was given")
        if hashlib.sha256(bytes((i * 11 + (i >> 8)) & 255 for i in range(1024))).digest() != summed:
            raise Fail("hash: not SHA-256 of the 1024 bytes")
    return script


def without(b):
    if re.search(r"tpm: ", b.text()):
        raise Fail("a line about a chip, where there is none")
    need(b.status("ls /dev/tpm0", "ls-status"), r"^ls-status=[1-9]", "no /dev/tpm0")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=300.0)
    args = ap.parse_args()
    arch = os.environ.get("QEMU_ARCH", "x86_64")
    work = args.workdir
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    if shutil.which("swtpm") is None:
        print("test-tpm: FAIL: no swtpm here: it is the chip (Debian and Ubuntu: apt install swtpm)")
        return 1
    try:
        for device, way in WAYS[arch].items():
            chip = Chip(work, device)
            try:
                boot(work, args.image, device, chip.options(device), args.timeout, with_chip(way))
            finally:
                chip.end()
            print(f"test-tpm: {device}: found by its {way}, one program at a time, an extension and a hash as hashlib has them")
        boot(work, args.image, "none", "", args.timeout, without)
        print("test-tpm: no chip: no line and no /dev/tpm0")
    except Exception as e:
        print(f"test-tpm: FAIL: {e}\ntest-tpm: logs in {work}")
        return 1
    print(f"test-tpm: PASS ({arch}); logs in {work}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
