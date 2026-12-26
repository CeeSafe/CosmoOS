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
  4. /sys/class/tpm/tpm0 has the registers, and 8 and 9 are what the loader must have
     measured: the image's own files, summed by scripts/mkmanifest.py.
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
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import mkmanifest  # noqa: E402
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


def firmware(arch):
    """Has QEMU start a firmware that knows the chip and measures into it, unless OVMF_CODE names one. Debian's plain
    ARM64 firmware (edk2 2025.02 on) does not; the one it builds for Secure Boot does, and starts anything while it has
    no keys. Before that release both did."""
    known = {"aarch64": ("/usr/share/AAVMF/AAVMF_CODE.secboot.fd", "/usr/share/AAVMF/AAVMF_CODE.ms.fd")}
    for path in known.get(arch, ()):
        if os.path.exists(path):
            os.environ.setdefault("OVMF_CODE", path)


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


def with_chip(way, expected):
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
        need(b.text(), r"^tpm: measuring the boot files into registers 8 and 9\r?$", "the loader's line")
        out = b.run("cat /sys/class/tpm/tpm0/tpm_version_major; cd /sys/class/tpm/tpm0/pcr-sha256; grep . 7 8 9 16; cd /")
        need(out, r"^2$", "the version")
        seen = {int(n): bytes.fromhex(v) for n, v in re.findall(r"^(\d+):([0-9A-F]{64})\r?$", out, re.M)}
        if seen.get(16) != after:
            raise Fail("/sys: register 16 is not what the chip said")
        for n, value in expected.items():
            if seen.get(n) != value:
                raise Fail(f"measured boot: register {n} is {seen.get(n, b'').hex()}, and the image's files make {value.hex()}")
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
    firmware(arch)
    work = args.workdir
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    if shutil.which("swtpm") is None:
        print("test-tpm: FAIL: no swtpm here: it is the chip (Debian and Ubuntu: apt install swtpm)")
        return 1
    image_files = [mkmanifest.esp_get(args.image, p) for p in mkmanifest.ESP_PATHS]
    expected = mkmanifest.registers(mkmanifest.esp_get(args.image, mkmanifest.MANIFEST_PATH), image_files)
    try:
        for device, way in WAYS[arch].items():
            chip = Chip(work, device)
            try:
                boot(work, args.image, device, chip.options(device), args.timeout, with_chip(way, expected))
            finally:
                chip.end()
            print(f"test-tpm: {device}: found by its {way}, one program at a time, an extension and a hash as hashlib has them; "
                  "the boot files measured")
        boot(work, args.image, "none", "", args.timeout, without)
        print("test-tpm: no chip: no line and no /dev/tpm0")
    except Exception as e:
        print(f"test-tpm: FAIL: {e}\ntest-tpm: logs in {work}")
        return 1
    print(f"test-tpm: PASS ({arch}); logs in {work}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
