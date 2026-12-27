#!/usr/bin/env python3
"""Prove why some boots stopped in the firmware before the loader's banner, and that they no longer do
(docs/audit/2026-12-24-firmware-net-report.md and 2026-12-27-firmware-bootindex-report.md).

    firmware-net-probe.py [--old] [--arch x86_64|aarch64] [--starts N] [--period MS] [IMAGE]

The firmware's network code asks the virtio-rng for numbers from its timers. When a timer
runs while another request of the firmware's waits, the driver's count of answers moves past
the one the outer request waits for, and it waits for ever. A quick device answers before a
timer can run, nearly always; so this one is told to be slow: four bytes a period.

  fixed  scripts/qemu-run.sh as it is: every start reaches the loader's banner.
  --old  the firmware's network on, as before: a start stops, with a request unanswered.

On x86 the network has a switch; AArch64's firmware starts the disk that `bootindex` names and
leaves the network card alone.

IMAGE is any CosmoOS disk image (default out/ARCH-debug/cosmoos.img); a copy is started. It
needs firmware whose network asks for random numbers (edk2 of 2024-05 or later; OVMF_CODE
names one); older firmware passes in both modes, and --old says so and fails. Exit 0 when the
mode shows what it should, else 1.
"""
import argparse
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "boot"))
import firmware_stall  # noqa: E402


def wrapped() -> None:
    """QEMU_WRAP runs this file with QEMU's command line: the virtio-rng made slow."""
    slow = "virtio-rng-pci,max-bytes=4,period=" + os.environ["PROBE_PERIOD"]
    args = [slow if a == "virtio-rng-pci" else a for a in sys.argv[2:]]
    if slow not in args:
        sys.exit("firmware-net-probe: scripts/qemu-run.sh has no virtio-rng-pci to slow down")
    os.execvp(args[0], args)


def start(image: Path, work: Path, i: int, old: bool, period: int, arch: str) -> tuple[bool, float, int, int]:
    log, trace = work / f"boot-{i}.log", work / f"rng-{i}.log"
    env = dict(os.environ, QEMU_ARCH=arch, QEMU_SMP="1", QEMU_TRACE_LOG=str(trace), PROBE_PERIOD=str(period),
               QEMU_WRAP=f"python3 {Path(__file__).resolve()} --wrapped", QEMU_FIRMWARE_NET="1" if old else "0")
    began = time.monotonic()
    with log.open("wb") as out:
        p = subprocess.Popen([str(ROOT / "scripts" / "qemu-run.sh"), str(image)], stdin=subprocess.DEVNULL, stdout=out,
                             stderr=subprocess.STDOUT, env=env, start_new_session=True)
        said = False
        while not said and time.monotonic() - began < firmware_stall.HANDOVER_S and p.poll() is None:
            time.sleep(0.05)
            said = b"cosmoboot-uefi" in log.read_bytes()
        took = time.monotonic() - began
        if p.poll() is None:
            os.killpg(p.pid, signal.SIGKILL)
        p.wait()
    seen = trace.read_text(errors="replace") if trace.exists() else ""
    return said, took, seen.count("virtio_rng_request"), seen.count("virtio_rng_pushed")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--starts", type=int, default=8)
    ap.add_argument("--period", type=int, default=60)
    ap.add_argument("image", nargs="?", type=Path)
    a = ap.parse_args()
    a.image = a.image or ROOT / "out" / f"{a.arch}-debug" / "cosmoos.img"
    if not a.image.is_file():
        sys.exit(f"firmware-net-probe: no image at {a.image} (make ARCH={a.arch} image)")
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "firmware-net-probe" / f"{a.arch}-{mode}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    stopped = 0
    for i in range(a.starts):
        image = work / "disk.img"
        shutil.copyfile(a.image, image)
        said, took, asked, answered = start(image, work, i, a.old, a.period, a.arch)
        print(f"  start {i}: {'the loader after' if said else 'STOPPED, given up after'} {took:.1f}s, "
              f"{asked} requests seen, {answered} answered", flush=True)
        stopped += not said
        if a.old and stopped:
            break
    ok = stopped > 0 if a.old else stopped == 0
    note = " (this firmware may be older than its network's random numbers)" if a.old and not ok else ""
    print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={mode}: {stopped} of {i + 1} starts stopped before the loader{note} ({work})")
    return 0 if ok else 1


if __name__ == "__main__":
    if sys.argv[1:2] == ["--wrapped"]:
        wrapped()
    sys.exit(main())
