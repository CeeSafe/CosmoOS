#!/usr/bin/env python3
"""Prove why a boot could stop in the firmware's random number generator: two requests at once
(docs/audit/2026-12-24-firmware-rng-report.md).

    firmware-rng-probe.py [--old] [--arch x86_64|aarch64]

edk2's driver for a virtio-rng puts each request in the same place and waits until the
device's count of answers equals the number this request will have. A request made while
another waits, from the function of a timer, moves the count on, and the outer one waits
for ever. The firmware's network code makes such requests from its timers.

One loader, built with a loop at its start that asks for the kernel's seed 2,000 times,
while a timer of its own asks for four bytes each millisecond, and then ends the machine.
  fixed  the loader's call holds the timers off: 2,000 answers.
  --old  the call as it was: the loop stops.

It needs QEMU and the firmware image, and no kernel. The loader is built in a throwaway
worktree; the log stays under out/firmware-rng-probe/<arch>-<mode>. Exit 0 when the mode
shows what it should, else 1.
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
CALLS = 2000
HELD = "    let level = boot.RaiseTPL(NOTIFY);\n"
LET_GO = "    boot.RestoreTPL(level);\n"
SAYS = '    lprintf("firmware: %u-byte seed from EFI_RNG_PROTOCOL\\n", (unsigned)COSMOBOOT_FW_SEED_MAX);\n'
LOOP = """
static unsigned g_nested;
static void EFIAPI nested(void *event, void *context)
{
    (void)event;
    EFI_RNG_PROTOCOL *rng = context;
    uint8_t four[4];
    g_nested += rng->GetRNG(rng, NULL, sizeof(four), four) == EFI_SUCCESS;
}
void probe_rng(void);
void probe_rng(void)
{
    static struct cosmoboot_info info;
    EFI_GUID guid = EFI_RNG_PROTOCOL_GUID;
    void *rng = NULL, *event = NULL;
    EFI_STATUS st = g_bs->LocateProtocol(&guid, NULL, &rng);
    EFI_STATUS(EFIAPI * create)(uint32_t, UINTN, void(EFIAPI *)(void *, void *), void *, void **) = 0;
    EFI_STATUS(EFIAPI * timer)(void *, uint32_t, uint64_t) = 0;
    memcpy(&create, &g_bs->CreateEvent, sizeof(create));
    memcpy(&timer, &g_bs->SetTimer, sizeof(timer));
    if (EFI_ERROR(st) || EFI_ERROR(create(0x80000200u, 8, nested, rng, &event)) || EFI_ERROR(timer(event, 1, 10000)))
        lputs("probe: no generator or no timer\\n");
    lputs("probe: starting\\n");
    unsigned n = 0;
    for (; n < CALLS; n++) {
        const char *from;
        info.fw_seed_len = 0;
        (void)loader_random(NULL, 0, &from);
        fw_seed(&info);
        if (info.fw_seed_len == 0)
            break;
    }
    lprintf("probe: %u answers, %u to the timer\\n", n, g_nested);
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
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "firmware-rng-probe" / f"{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix=f"fwrng-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        firmware = tree / "boot" / "uefi" / "firmware.c"
        edit(firmware, SAYS, "")
        if a.old:
            call = tree / "boot" / "uefi" / "random.cee"
            edit(call, HELD, "")
            edit(call, LET_GO, "")
        firmware.write_text(firmware.read_text() + LOOP)
        banner = '    lprintf("\\n%s v%u\\n", LOADER_NAME, LOADER_VERSION);\n'
        edit(tree / "boot" / "uefi" / "main.c", banner, banner + "    extern void probe_rng(void);\n    probe_rng();\n")
        name = "BOOTX64.EFI" if a.arch == "x86_64" else "BOOTAA64.EFI"
        loader = tree / "out" / f"{a.arch}-release" / "boot" / name
        make = "gmake" if sys.platform == "darwin" else "make"
        with (work / "build.log").open("w") as log:
            subprocess.run([make, "-C", str(tree), "-j4", f"ARCH={a.arch}", "BUILD=release", str(loader)],
                           stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=1200)
        nothing = work / "nothing"
        nothing.write_bytes(bytes(512))
        image = work / "loader.img"
        subprocess.run([str(tree / "scripts" / "mkimage.sh"), str(image), str(loader)] + [str(nothing)] * 4, check=True,
                       stdout=subprocess.DEVNULL, env=dict(os.environ, ARCH=a.arch))
        run = work / "run"
        shutil.rmtree(run, ignore_errors=True)
        run.mkdir()
        boot = subprocess.Popen([str(tree / "scripts" / "qemu-run.sh"), str(image)], cwd=run, stdin=subprocess.DEVNULL,
                                stdout=(work / "boot.log").open("wb"), stderr=subprocess.STDOUT, start_new_session=True,
                                env=dict(os.environ, QEMU_ARCH=a.arch, QEMU_DISKS="boot", QEMU_SMP="1",
                                         QEMU_VCON=str(run / "vcon.log")))
        try:
            boot.wait(timeout=30 if a.arch == "x86_64" else 60)
        except subprocess.TimeoutExpired:
            os.killpg(boot.pid, 9)
            boot.wait()
        said = (work / "boot.log").read_text(errors="replace")
        started = "probe: starting" in said
        ended = re.search(r"probe: (\d+) answers, (\d+) to the timer", said)
        if a.old:
            ok = started and ended is None
        else:
            ok = ended is not None and int(ended.group(1)) == CALLS and int(ended.group(2)) > 0
        seen = ended.group(0) if ended else "started, and stopped in the firmware" if started else "it did not start"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
