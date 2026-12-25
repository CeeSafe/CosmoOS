#!/usr/bin/env python3
"""Give the kernel's file the list of places in its image that hold an address.

    kernel-slide.py --ld LD --objcopy OBJCOPY --script linker.ld --flags "..."
                    --work DIR kernel.elf OBJECT...

The loader runs the kernel at its linked address plus a slide it picks at each
boot (docs/boot/design.md, "The kernel's address"), so it has to know which
bytes to add the slide to. They are the linker's absolute relocations: this
links the same objects once more with --emit-relocs, takes them from there, and
puts them into kernel.elf as the section .cosmo.slide, whose layout elf.cee
reads.

It then proves the list: the same objects are linked for another address, and
kernel.elf's image with the slide added at the listed places has to be that
image, byte for byte (but for the build id, a hash of the file). A relocation
missed, or of a kind this does not know, fails the build, not a boot.
"""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import sys

STEP = 0x10000          # elf.cee's SLIDE_STEP
PROOF = 0x2A35 * STEP   # an address a boot could pick, with bits in every byte the slide reaches
SHF_ALLOC, SHT_RELA, SHT_NOBITS = 2, 4, 8

# (e_machine, relocation) -> how many bytes hold the address, 0 for those that hold a distance inside the image
# or an address's offset in its page, which a slide of whole pages leaves alone.
KINDS = {
    (62, 1): 8,       # R_X86_64_64
    (62, 2): 0,       # R_X86_64_PC32
    (62, 4): 0,       # R_X86_64_PLT32
    (62, 11): 4,      # R_X86_64_32S
    (183, 257): 8,    # R_AARCH64_ABS64
    (183, 261): 0,    # R_AARCH64_PREL32
    (183, 275): 0,    # R_AARCH64_ADR_PREL_PG_HI21
    (183, 277): 0,    # R_AARCH64_ADD_ABS_LO12_NC
    (183, 278): 0,    # R_AARCH64_LDST8_ABS_LO12_NC
    (183, 279): 0,    # R_AARCH64_TSTBR14
    (183, 280): 0,    # R_AARCH64_CONDBR19
    (183, 282): 0,    # R_AARCH64_JUMP26
    (183, 283): 0,    # R_AARCH64_CALL26
    (183, 284): 0,    # R_AARCH64_LDST16_ABS_LO12_NC
    (183, 285): 0,    # R_AARCH64_LDST32_ABS_LO12_NC
    (183, 286): 0,    # R_AARCH64_LDST64_ABS_LO12_NC
    (183, 299): 0,    # R_AARCH64_LDST128_ABS_LO12_NC
}


class Elf:
    """A linked ELF64 file: its sections, and the image its PT_LOADs make."""

    def __init__(self, path):
        self.data = d = Path(path).read_bytes()
        self.machine, = struct.unpack_from("<H", d, 18)
        phoff, shoff = struct.unpack_from("<QQ", d, 32)
        phnum, _, shnum, names = struct.unpack_from("<HHHH", d, 56)
        # name type flags addr offset size link info align entsize
        self.sections = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * 64) for i in range(shnum)]
        self.names = self.sections[names][4]
        # type flags offset vaddr paddr filesz memsz align
        loads = [p for p in (struct.unpack_from("<IIQQQQQQ", d, phoff + i * 56) for i in range(phnum)) if p[0] == 1]
        self.base = min(p[3] for p in loads)
        self.image = bytearray(max(p[3] + p[6] for p in loads) - self.base)
        for p in loads:
            self.image[p[3] - self.base:p[3] - self.base + p[5]] = d[p[2]:p[2] + p[5]]

    def name(self, section):
        at = self.names + section[0]
        return self.data[at:self.data.index(b"\0", at)].decode()


def places(elf):
    """The image offsets of the 8-byte addresses, and of the 4-byte ones."""
    found = {8: set(), 4: set()}
    for s in elf.sections:
        if s[1] != SHT_RELA or not elf.sections[s[7]][2] & SHF_ALLOC:
            continue
        for at in range(s[4], s[4] + s[5], 24):
            offset, info = struct.unpack_from("<QQ", elf.data, at)
            kind = info & 0xffffffff
            size = KINDS.get((elf.machine, kind))
            if size is None:
                sys.exit(f"kernel-slide: relocation type {kind} at {offset:#x} in {elf.name(elf.sections[s[7]])}: "
                         "add it to KINDS, or link the kernel without it")
            if size:
                found[size].add(offset - elf.base)
    return sorted(found[8]), sorted(found[4])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("ld", "objcopy", "script", "flags", "work"):
        ap.add_argument("--" + name, required=True)
    ap.add_argument("kernel")
    ap.add_argument("objects", nargs="+")
    a = ap.parse_args()
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)

    def link(out, script, *more):
        subprocess.run([a.ld, *a.flags.split(), *more, "-T", str(script), "-o", str(out), *a.objects], check=True)
        return Elf(out)

    kernel = Elf(a.kernel)
    wide, narrow = places(link(work / "relocs.elf", a.script, "--emit-relocs"))
    if max(s[8] for s in kernel.sections if s[2] & SHF_ALLOC) > STEP:
        sys.exit(f"kernel-slide: a section is aligned to more than the slide's step of {STEP:#x}")

    text = Path(a.script).read_text()
    moved_base = kernel.base + PROOF
    text, n = re.subn(r"^KERNEL_VMA = 0x[0-9A-Fa-f]+;$", f"KERNEL_VMA = {moved_base:#x};", text, flags=re.M)
    if n != 1:
        sys.exit(f"kernel-slide: {a.script} does not set KERNEL_VMA once")
    (work / "moved.ld").write_text(text)
    moved = link(work / "moved.elf", work / "moved.ld")

    image = kernel.image
    for at in wide:
        struct.pack_into("<Q", image, at, struct.unpack_from("<Q", image, at)[0] + PROOF)
    for at in narrow:
        struct.pack_into("<I", image, at, struct.unpack_from("<I", image, at)[0] + PROOF)
    for elf in (kernel, moved):
        for s in elf.sections:
            if s[1] != SHT_NOBITS and elf.name(s) == ".note.gnu.build-id":
                elf.image[s[3] - elf.base:s[3] - elf.base + s[5]] = bytes(s[5])
    if moved.base != moved_base or image != moved.image:
        at = next((i for i, (x, y) in enumerate(zip(image, moved.image)) if x != y), min(len(image), len(moved.image)))
        sys.exit(f"kernel-slide: the image with its {len(wide)} + {len(narrow)} addresses moved is not the one linked "
                 f"there: they differ at {kernel.base + at:#x}")

    table = work / "table"
    table.write_bytes(b"COSMOSLD" + struct.pack(f"<II{len(wide) + len(narrow)}I", len(wide), len(narrow), *wide, *narrow))
    subprocess.run([a.objcopy, f"--add-section=.cosmo.slide={table}", a.kernel], check=True)
    for name in ("relocs.elf", "moved.elf"):
        (work / name).unlink()


if __name__ == "__main__":
    main()
