#!/usr/bin/env python3
"""The oldest system that a machine still starts (backlog BOOT-5; docs/boot/design.md, "Older systems").

    floor_test.py --image cosmoos.img --key KEY --workdir DIR [--timeout S]

One variable store for every boot, as one machine has. A kernel's security version is a number in its ELF note, so
"another release" is the same kernel with another number there, and the manifest signed again.

  install   the image as it was built installs itself on a blank disk;
  stick     the live image with security version 3 boots, and says nothing on its ESP: it is no system of this machine's;
  newer     the disk with security version 2 boots, and only then says so on its ESP: nothing is refused yet. Before that
            the store got a floor of 9 as a running system can make one: it counts for nothing, and goes;
  raised    its next start raises the floor to 2. cosmo-upgrade then refuses a properly signed set of the older version
            before it writes anything;
  older     the disk with the older kernel, properly signed: the loader refuses it;
  live      so it does the older live image;
  kept      and the newer one still starts, which leaves the floor as it is.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import efivars  # noqa: E402
import mkmanifest  # noqa: E402
import modsign  # noqa: E402
from encrypt_test import dev_by_size, sparse_disk  # noqa: E402
from install_test import Boot, Fail, firmware_vars, need, EXIT_SUCCESS, ROOT  # noqa: E402

DISK_MIB, SET_MIB = 512, 80
KERNEL, VERSION = "::/cosmo/kernel.elf", "::/cosmo.ver"
FLOOR = efivars.guid("c05305ec-5afe-4b00-9a77-434f534d4f31")
NOTE = struct.pack("<III8s", 6, 4, 2, b"COSMO")
RAISED = r"^verified boot: from now on this machine starts no system whose security version is below 2; it was 0\r?$"


def with_version(kernel, version):
    """The kernel image with another security version."""
    at = kernel.find(NOTE)
    if at < 0 or kernel.find(NOTE, at + 1) >= 0:
        raise Fail("the kernel does not carry one security version")
    return kernel[:at + len(NOTE)] + struct.pack("<I", version) + kernel[at + len(NOTE) + 4:]


def kept_version(disk):
    try:
        data = mkmanifest.esp_get(disk, VERSION)
    except subprocess.CalledProcessError:
        return 0
    if data[:8] != b"COSMOVER" or len(data) != 512:
        raise Fail(f"\\cosmo.ver is not what it should be: {data[:16]!r}")
    return struct.unpack_from("<I", data, 8)[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--key", required=True, help="the key the manifest is signed with")
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=300.0)
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    seed = modsign.read_hex_key(args.key, "signing key")
    arch = os.environ.get("QEMU_ARCH", "x86_64")
    disk, live, variables, parts = (os.path.join(args.workdir, n) for n in ("disk.img", "live.img", "vars.fd", "set.img"))
    sparse_disk(disk, DISK_MIB)
    shutil.copyfile(args.image, live)
    firmware_vars(variables)
    old = mkmanifest.esp_get(args.image, KERNEL)

    def environment(disks):
        extra = " ".join([os.environ.get("QEMU_EXTRA", "")] + [
            f"-drive if=none,id=x{i},format=raw,file={d} -device virtio-blk-pci,drive=x{i}" for i, d in enumerate(disks[1:])])
        return {"QEMU_DISKS": "boot", "QEMU_VARS": variables, "QEMU_EXTRA": extra.strip()}

    def release(image, version):
        mkmanifest.esp_put(image, KERNEL, with_version(old, version))
        mkmanifest.resign_image(image, seed)

    def boots(name, disks, script):
        b = Boot(name, disks[0], args.workdir, environment(disks), args.timeout)
        try:
            b.wait_prompt("the first prompt")
            script(b)
            rc = b.finish()
            if rc != EXIT_SUCCESS:
                raise Fail(f"QEMU exit code {rc}, expected {EXIT_SUCCESS}")
        except Fail as e:
            b.kill()
            raise Fail(f"{name}: {e}")
        except BaseException:
            b.kill()
            raise
        print(f"test-floor: {name}: ok in {b.elapsed():.1f}s", flush=True)

    def refused(name, image):
        """The loader gives up on the image, and no kernel starts."""
        path = os.path.join(args.workdir, f"boot-{name}.log")
        with open(path, "wb") as log, open(os.path.join(args.workdir, f"boot-{name}-qemu.log"), "wb") as err:
            p = subprocess.Popen([os.path.join(ROOT, "scripts", "qemu-run.sh"), image], stdin=subprocess.DEVNULL, stdout=log,
                                 stderr=err, env={**os.environ, **environment([image])})
            try:
                end = time.monotonic() + args.timeout
                text = ""
                while "refusing to boot" not in text:
                    if time.monotonic() > end or p.poll() is not None:
                        raise Fail(f"{name}: the loader did not refuse it")
                    time.sleep(0.3)
                    with open(path, encoding="utf-8", errors="replace") as f:
                        text = f.read()
            finally:
                p.kill()
                p.wait()
        need(text, r"^verified boot: this system's security version is 0, and this machine starts none below 2\r?$", name)
        if "jumping to kernel" in text:
            raise Fail(f"{name}: the kernel started")
        print(f"test-floor: {name}: refused", flush=True)

    def install(b):
        need(b.run("sysctl kernel.security_version"), r"^kernel\.security_version = 0\r?$", "the build's version")
        dev = dev_by_size(b.run("cosmo-install --list"), DISK_MIB, "the disk")
        need(b.status(f"cosmo-install {dev}", "install"), r"^install=0\r?$", "cosmo-install")

    def stick(b):
        need(b.run("sysctl kernel.security_version"), r"^kernel\.security_version = 3\r?$", "the version")

    def newer(b):
        if re.search(r"^verified boot: .*security version", b.text(), re.M):
            raise Fail("the loader spoke of security versions before one completed a boot")
        need(b.run("sysctl kernel.security_version"), r"^kernel\.security_version = 2\r?$", "the version")

    def raised(b):
        need(b.text(), RAISED, "the floor going up")
        dev = dev_by_size(b.run("cosmo-install --list"), SET_MIB, "the older set")
        need(b.status(f"mkdir -p /mnt/set && mount -t vfat -o ro /dev/{dev} /mnt/set", "mount"), r"^mount=0\r?$", "the set")
        out = b.status("cosmo-upgrade /mnt/set", "upgrade")
        need(out, r"^cosmo-upgrade: /mnt/set has security version 0, and this machine starts none below 2 since that ran here: "
             r"nothing written\r?$", "the older set")
        need(out, r"^upgrade=3\r?$", "the older set")

    def kept(b):
        if re.search(r"^verified boot: .*security version", b.text(), re.M):
            raise Fail("the floor moved again")

    try:
        boots("install", [live, disk], install)
        if kept_version(disk) != 0 or kept_version(live) != 0:
            raise Fail("version 0 was written down")
        release(live, 3)
        boots("stick", [live], stick)
        if kept_version(live) != 0:
            raise Fail("a live system says that it completed a boot")
        release(live, 0)
        release(disk, 2)
        efivars.add(variables, variables, efivars.variable("CosmoFloor", FLOOR, struct.pack("<I", 9), 0x07))
        boots("newer", [disk], newer)
        if kept_version(disk) != 2:
            raise Fail("the boot that completed did not say so on the ESP")
        # The older set, as a release has it: under the release's names, with its signed sums.
        files = {f"cosmoos-{arch}-{n}": mkmanifest.esp_get(args.image, f"::/cosmo/{n}")
                 for n in ("kernel.elf", "boot.tar", "cmdline", "manifest")}
        sums = "".join(f"{hashlib.sha256(d).hexdigest()}  {n}\n" for n, d in files.items()).encode()
        files["SHA256SUMS"] = sums
        files["SHA256SUMS.sig"] = modsign.detached(seed, sums)
        sparse_disk(parts, SET_MIB)
        subprocess.run(["mformat", "-i", parts, "-F", "::"], check=True)
        for n, d in files.items():
            path = os.path.join(args.workdir, "set-" + n)
            with open(path, "wb") as f:
                f.write(d)
            subprocess.run(["mcopy", "-i", parts, path, f"::/{n}"], check=True)
        boots("raised", [disk, parts], raised)
        release(disk, 0)
        refused("older", disk)
        refused("live", live)
        release(disk, 2)
        boots("kept", [disk], kept)
    except Exception as e:
        print(f"test-floor: FAIL: {e}\ntest-floor: logs in {args.workdir}")
        return 1
    print(f"test-floor: PASS ({arch}); logs in {args.workdir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
