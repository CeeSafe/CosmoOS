#!/usr/bin/env python3
"""An encrypted root whose key the TPM keeps (backlog BOOT-9; docs/userland/design.md, "A key that the TPM keeps").

    tpm_unlock_test.py --image cosmoos.img --key KEY --workdir DIR [--timeout S]

swtpm is the chip, one for the whole test, as a machine has one.

  install   the live image installs an encrypted root on a blank disk;
  enroll    the disk, its passphrase typed: a wrong one enrolls nothing, the right one a slot that
            `cosmo-key list` calls the TPM's; the last passphrase still can't be removed;
  settle    the disk again. The loader made itself a boot entry on the boot before, and the firmware records which
            entries it tried, so the passphrase may be asked for once more; the key is sealed again by itself;
  alone     the disk again: no prompt, the TPM's slot opens the root;
  thief     a disk with the installed one's ESP and no root, and the encrypted root on another disk beside it. Its
            loader, kernel, archive, command line and boot entry are the installed system's, so the chip has seen just
            what it saw when that started; but it ends in the live system's root shell. That one asks the chip, and
            gets nothing, since init closed register 11 before the shell;
  changed   the disk with another command line, signed again: the passphrase is asked for, once,
  again     and then it starts by itself;
  unwritable  with a \\cosmo.tpm that enroll can't write over: it says so, and the slot is as it was;
  kept      so that with the old file the root opens as before;
  no-chip   the disk in a machine with no TPM: the passphrase is asked for;
  removed   the slot removed (on the boot before), and the passphrase's given the least cost there is: it is
            asked for, and nothing said of a TPM;
  signed    the disk under firmware with Secure Boot on, and enrolled again: now the signer counts,
  upgraded  so that yet another command line, properly signed, changes nothing;
  unsigned  and the firmware without Secure Boot does: the passphrase is asked for.
The last three need edk2 built with Secure Boot (security_test.py's SECURE_FIRMWARE) and a signed loader.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import os
import re
import shutil
import struct
import sys
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import efivars  # noqa: E402
import mkmanifest  # noqa: E402
import modsign  # noqa: E402
from encrypt_test import PASS1, WRONG, clone, converse, dev_by_size, sparse_disk, unlock_at_boot  # noqa: E402
from install_test import Boot, Fail, need, EXIT_SUCCESS, SS  # noqa: E402
from security_test import CERTIFICATE, SECURE_FIRMWARE, secure_env  # noqa: E402
from tpm_test import Chip  # noqa: E402
from tpm_test import firmware as chips_firmware  # noqa: E402

DEVICE = {"x86_64": "tpm-crb", "aarch64": "tpm-tis-device"}
DISK_MIB = 512
CMDLINE = "::/cosmo/cmdline"
SECRET = "::/cosmo.tpm"
OPENED = r"^cosmo-tpm: unlocked with slot 1, which the TPM keeps\r?$"
CHANGED = r"^cosmo-tpm: changed since the TPM was given the key: the command line, the kernel, the boot archive or the manifest; asking for a passphrase\r?$"
CLOSED = r"^cosmo-tpm: the TPM gives nothing more until the next start; asking for a passphrase\r?$"
SEALED = r"^cosmo-tpm: slot 1 opens by the TPM while the loader, the kernel and the command line are the same\r?$"
ENROLL = "a passphrase for this pool: "


def run(args, name, disks, script, replies=(), chip=True, may=False, firmware=None):
    """One boot of disks[0], the rest beside it, with the machine's chip in it or not. `may`: whether the passphrase is
    asked for is not known."""
    device = DEVICE[os.environ.get("QEMU_ARCH", "x86_64")]
    c = Chip(args.workdir, "chip") if chip else None
    env = dict(firmware or {"QEMU_EXTRA": os.environ.get("QEMU_EXTRA", "")}, QEMU_DISKS="boot")
    extra = [env.get("QEMU_EXTRA", ""), c.options(device) if chip else ""] + [
        f"-drive if=none,id=x{i},format=raw,file={d} -device virtio-blk-pci,drive=x{i}" for i, d in enumerate(disks[1:])]
    try:
        b = Boot(name, disks[0], args.workdir, dict(env, QEMU_EXTRA=" ".join(extra).strip()), args.timeout)
        try:
            while may and not re.search(r"passphrase for cosmo-root: |which the TPM keeps", b.text()):
                if b.proc.poll() is not None or time.monotonic() > b.deadline:
                    raise Fail("neither the passphrase nor the TPM")
                time.sleep(0.1)
            if not may or "passphrase for cosmo-root: " in b.text():
                unlock_at_boot(b, replies, "the passphrase")
            b.wait_prompt("the first prompt")
            if not replies and "passphrase for cosmo-root: " in b.text():
                raise Fail("a passphrase was asked for")
            script(b)
            for bad in ("KERNEL PANIC", "KASSERT", "page fault in kernel", "register 11 not extended"):
                if bad in b.text():
                    raise Fail(f"the log has '{bad}'")
            rc = b.finish()
            if rc != EXIT_SUCCESS:
                raise Fail(f"QEMU exit code {rc}, expected {EXIT_SUCCESS}")
        except BaseException:
            b.kill()
            raise
    except Fail as e:
        raise Fail(f"{name}: {e}")
    finally:
        if c:
            c.end()
    print(f"test-tpm-unlock: {name}: ok in {b.elapsed():.1f}s", flush=True)


def forget_partition(path, index):
    """Takes partition `index` (from 1) out of a disk's GPT, both copies."""
    with open(path, "r+b") as f:
        for lba in (1, os.path.getsize(path) // SS - 1):
            f.seek(lba * SS)
            header = bytearray(f.read(SS))
            at, count, size = struct.unpack_from("<QII", header, 72)
            f.seek(at * SS)
            entries = bytearray(f.read(count * size))
            entries[(index - 1) * size:index * size] = bytes(size)
            f.seek(at * SS)
            f.write(entries)
            struct.pack_into("<I", header, 88, zlib.crc32(entries))
            struct.pack_into("<I", header, 16, 0)
            struct.pack_into("<I", header, 16, zlib.crc32(header[:92]))
            f.seek(lba * SS)
            f.write(header)


def enroll(b, reply, status):
    out = converse(b, "cosmo-tpm enroll", [(ENROLL, reply)], "cosmo-tpm enroll") + b.run("echo enroll=$?")
    need(out, rf"^enroll={status}\r?$", "cosmo-tpm enroll")
    if reply in out:
        raise Fail("the passphrase was echoed")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--key", required=True, help="the key the manifest is signed with")
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=300.0)
    args = ap.parse_args()
    if shutil.which("swtpm") is None:
        print("test-tpm-unlock: FAIL: no swtpm here: it is the chip (Debian and Ubuntu: apt install swtpm)")
        return 1
    if os.path.isdir(args.workdir):
        shutil.rmtree(args.workdir)
    os.makedirs(args.workdir)
    disk, live, root = (os.path.join(args.workdir, f"{n}.img") for n in ("disk", "live", "root"))
    sparse_disk(disk, DISK_MIB)
    shutil.copyfile(args.image, live)

    def closed(b):
        value = need(b.run("cat /sys/class/tpm/tpm0/pcr-sha256/11"), r"^([0-9A-F]{64})\r?$", "register 11").group(1)
        if int(value, 16) == 0:
            raise Fail("register 11 is still zero: any program could ask the chip")

    def install(b):
        closed(b)
        dev = dev_by_size(b.run("cosmo-install --list"), DISK_MIB, "the disk")
        out = converse(b, f"cosmo-install --encrypt {dev}",
                       [("new passphrase: ", PASS1), ("new passphrase again: ", PASS1)], "cosmo-install --encrypt")
        need(out + b.run("echo install=$?"), r"^install=0\r?$", "cosmo-install --encrypt")

    def first(b):
        closed(b)
        need(enroll(b, WRONG, 1), r"^cosmo-tpm: that passphrase opens no slot\r?$", "a wrong passphrase")
        need(enroll(b, PASS1, 0), SEALED, "what it is sealed to")
        need(b.run("cosmo-key list"), r"^slot 1: the TPM \(cosmo-tpm\)\r?$", "cosmo-key list")
        need(b.run("cosmo-key remove 0"), r"not removed: it is the last passphrase\r?$", "the last passphrase")

    def settle(b):
        if "passphrase for cosmo-root: " in b.text():
            need(b.text(), r"^cosmo-tpm: changed since the TPM was given the key: the loader or the way to it; asking", "why")
            need(b.text(), SEALED, "the key sealed again")

    def alone(b):
        need(b.text(), OPENED, "the TPM's slot")
        need(b.text(), r"^init: switched to the disk root \S+ \(root=boot-disk\)\r?$", "the root")
        closed(b)

    def thief(b):
        need(b.text(), r"^init: the boot disk has no CosmoOS root partition; the live root stays", "the live system")
        dev = need(b.run("blkid"), r'^/dev/(\S+?): .*TYPE="cosmofs" ENCRYPTED="yes"', "the disk's root").group(1)
        out = converse(b, f"cosmo-tpm boot {dev}", [("passphrase for cosmo-root: ", WRONG)] * 3, "cosmo-tpm boot")
        need(out + b.run("echo boot=$?"), r"^boot=3\r?$", "three wrong passphrases")
        need(out, CLOSED, "the chip's refusal")

    def changed(b):
        need(b.text(), CHANGED, "the changed command line")
        need(b.text(), SEALED, "the key sealed again")

    def keeps(b, what):
        """The secret's one file in /etc."""
        need(b.run("echo /etc/cosmo-tpm.key*"), r"^/etc/cosmo-tpm\.key\r?$", what)

    def unwritable(b):
        need(b.text(), r"^cosmo-tpm: no \\cosmo\.tpm on the ESP; asking for a passphrase\r?$", "a file that is not the TPM's")
        need(enroll(b, PASS1, 1), r"^cosmo-tpm: \\cosmo\.tpm could not be written to the ESP\r?$", "why")
        keeps(b, "the secret of a slot that was taken back")

    def stopped(b):
        """As if the machine had stopped after the slot, and before the new secret had its place."""
        alone(b)
        b.run("mv /etc/cosmo-tpm.key /etc/cosmo-tpm.key.new")

    def no_chip(b):
        need(b.text(), r"^cosmo-tpm: this machine has no TPM that the kernel can reach; asking for a passphrase\r?$", "no chip")
        keeps(b, "the secret whose place was not taken")
        out = converse(b, "cosmo-key remove 1", [("a passphrase for cosmo-root: ", PASS1)], "cosmo-key remove 1")
        need(out + b.run("echo remove=$?"), r"^remove=0\r?$", "cosmo-key remove 1")
        out = converse(b, "cosmo-key change --memory 8", [("current passphrase for cosmo-root: ", PASS1), ("new passphrase: ", PASS1),
                       ("new passphrase again: ", PASS1)], "cosmo-key change")
        need(out + b.run("echo change=$?"), r"^change=0\r?$", "cosmo-key change")

    def removed(b):
        if re.search(r"^cosmo-tpm: ", b.text(), re.M):
            raise Fail("something said of a TPM that no slot is for")

    def another_command_line(word):
        mkmanifest.esp_put(disk, CMDLINE, mkmanifest.esp_get(disk, CMDLINE).rstrip() + word + b"\n")
        mkmanifest.resign_image(disk, modsign.read_hex_key(args.key, "signing key"))

    def signed(b):
        need(enroll(b, PASS1, 0), r"^cosmo-tpm: slot 1 opens by the TPM while Secure Boot is on and the loader's signer is "
             r"the same\r?$", "what it is sealed to")

    def upgraded(b):
        need(b.text(), OPENED, "the TPM's slot")

    def unsigned(b):
        need(b.text(), r"^cosmo-tpm: changed since the TPM was given the key: Secure Boot or the loader's signer; asking for a "
             r"passphrase\r?$", "Secure Boot off")
        need(b.text(), SEALED, "the key sealed again, to the files")

    arch = os.environ.get("QEMU_ARCH", "x86_64")
    pair = next((p for p in SECURE_FIRMWARE[arch] if all(map(os.path.exists, p))), None)
    chips_firmware(arch)   # for every boot that names no other
    try:
        run(args, "install", [live, disk], install)
        run(args, "enroll", [disk], first, [PASS1])
        run(args, "settle", [disk], settle, [PASS1], may=True)
        run(args, "alone", [disk], alone)
        clone(disk, live)
        forget_partition(live, 2)
        clone(disk, root)
        forget_partition(root, 1)
        run(args, "thief", [live, root], thief)
        another_command_line(b" more=1")
        run(args, "changed", [disk], changed, [PASS1])
        run(args, "again", [disk], alone)
        kept = mkmanifest.esp_get(disk, SECRET)
        mkmanifest.esp_put(disk, SECRET, kept[:-1])
        run(args, "unwritable", [disk], unwritable, [PASS1])
        mkmanifest.esp_put(disk, SECRET, kept)
        run(args, "kept", [disk], stopped)
        run(args, "no-chip", [disk], no_chip, [PASS1], chip=False)
        run(args, "removed", [disk], removed, [PASS1])
        if pair is None:
            print("test-tpm-unlock: signed, upgraded, unsigned: SKIPPED (no firmware with Secure Boot here)")
        else:
            variables = os.path.join(args.workdir, "secure-vars.fd")
            efivars.enroll(pair[1], variables, mkmanifest.esp_get(args.image, CERTIFICATE))
            firmware = secure_env(arch, pair[0], variables)
            run(args, "signed", [disk], signed, [PASS1], firmware=firmware)
            another_command_line(b" more=2")
            run(args, "upgraded", [disk], upgraded, firmware=firmware)
            run(args, "unsigned", [disk], unsigned, [PASS1])
    except Exception as e:
        print(f"test-tpm-unlock: FAIL: {e}\ntest-tpm-unlock: logs in {args.workdir}")
        return 1
    print(f"test-tpm-unlock: PASS; logs in {args.workdir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
