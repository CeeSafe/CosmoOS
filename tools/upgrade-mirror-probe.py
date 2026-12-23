#!/usr/bin/env python3
"""Prove the two defects behind main's failing upgrade and mirror tests
(docs/audit/2026-12-23-main-checks-report.md).

    upgrade-mirror-probe.py --case upgrade|mirror [--old]
                            [--arch x86_64|aarch64] [--tree REV] [--fix REV]

  upgrade  cosmo-upgrade runs on the release it replaces. It read the ESP
           in commands of this build's COSMO_BLKCTL_IO_MAX (256 KiB), and
           the released kernels, up to v1.1.3, refuse more than 32 KiB. A
           release build's tests/boot/upgrade_test.py, from v1.0.3:
             fixed  PASS.
             --old  the first set that gets as far as the ESP is refused
                    with `reading the FAT: Invalid argument`.
  mirror   The loader put a newly met CosmoOS disk first in BootOrder,
           ahead of the one it was started from. `make test-mirror
           MIRROR_STAGES=esp` in a release build:
             fixed  PASS.
             --old  the boot after a mirror's second disk was seen starts
                    from that disk, so the rollback's `the ESP on X is
                    Y's` names the two the other way round. x86-64 only:
                    the stage keeps the firmware's variables on the ESP
                    (OVMF's NvVars), which AAVMF does not.

--old reverse-applies the whole fix commit in a throwaway worktree. Logs
stay under out/upgrade-mirror-probe/<case>-<arch>-<mode>. Exit 0 when the
mode shows what it should, else 1.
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
SUBJECT = {
    "upgrade": "cosmo-upgrade: disk commands every released kernel takes",
    "mirror": "loader: another copy's boot entry goes behind the running one's",
}
BOOT_TIMEOUT = {"x86_64": 300, "aarch64": 380}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--case", choices=("upgrade", "mirror"), required=True)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--tree", default="HEAD")
    ap.add_argument("--fix", help="the fix commit (default: found by its subject)")
    a = ap.parse_args()
    if a.case == "mirror" and a.arch != "x86_64":
        ap.error("--case mirror is x86-64 only (see above)")
    mode = "old" if a.old else "fixed"
    work = ROOT / "out" / "upgrade-mirror-probe" / f"{a.case}-{a.arch}-{mode}"
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        sys.exit(f"refusing to overwrite nonempty probe output {work}")
    # A short path: a unix socket's is at most 104 bytes on macOS.
    tree = Path(tempfile.mkdtemp(prefix=f"ump-{a.arch[:3]}-{mode}-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            sha = a.fix or subprocess.check_output(
                ["git", "-C", str(ROOT), "log", "-1", "--format=%H", "--fixed-strings", f"--grep={SUBJECT[a.case]}",
                 a.tree], text=True).strip()
            if not sha:
                sys.exit(f"no commit '{SUBJECT[a.case]}' reachable from {a.tree}; name it with --fix")
            patch = subprocess.check_output(["git", "-C", str(ROOT), "show", "--format=", sha])
            subprocess.run(["git", "-C", str(tree), "apply", "-R"], input=patch, check=True)
        out = tree / "out" / "o"
        make = ["gmake" if sys.platform == "darwin" else "make", "-C", str(tree), "-j4", f"ARCH={a.arch}",
                "BUILD=release", f"OUT={out}", f"PORTS_CACHE={ROOT / '.cache' / 'ports'}"]
        cache = ROOT / ".cache" / "releases" / "v1.0.3"
        relset = out / "set"
        if a.case == "mirror":
            steps = [make + ["image"], make + ["MIRROR_STAGES=esp", "test-mirror"]]
            logs, name = out / "test-mirror", "test-mirror"
        else:
            keys = Path(os.environ.get("COSMO_KEYDIR", Path.home() / ".config" / "cosmoos" / "keys"))
            steps = [make + ["image"], make + [f"RELEASE_DIR={relset}", "release-set"],
                     [sys.executable, str(ROOT / "tools" / "fetch-release.py"), "--tag", "v1.0.3", "--arch", a.arch,
                      "--dest", str(cache)],
                     [sys.executable, str(tree / "tests" / "boot" / "upgrade_test.py"),
                      "--base", str(cache / f"cosmoos-{a.arch}.img"), "--set", str(relset),
                      "--pub", str(keys / "dev.pub"), "--arch", a.arch, "--workdir", str(out / "test-upgrade"),
                      "--timeout", str(BOOT_TIMEOUT[a.arch])]]
            logs, name = out / "test-upgrade", "test-upgrade"
        env = dict(os.environ, QEMU_ARCH=a.arch)
        rc = 0
        with (work / "run.log").open("w") as log:
            for step in steps:
                rc = subprocess.run(step, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, env=env,
                                    timeout=3600, start_new_session=True).returncode
                if rc != 0:
                    break
        text = (work / "run.log").read_text(errors="replace")
        verdict = re.search(rf"^{name}: (PASS|FAIL).*$", text, re.M)
        said = verdict.group(0) if verdict else "no verdict"
        for f in logs.glob("boot-*.log") if logs.is_dir() else ():
            shutil.copy(f, work)
        if not a.old:
            ok, seen = rc == 0 and said.startswith(f"{name}: PASS"), said
        elif a.case == "upgrade":
            boot = work / "boot-refuse.log"
            m = re.search(r"^cosmo-upgrade: \S+: reading the FAT: Invalid argument; nothing written\r?$",
                          boot.read_text(errors="replace") if boot.exists() else "", re.M)
            ok = rc != 0 and said.startswith(f"{name}: FAIL") and m is not None
            seen = m.group(0).strip() if ok else f"no such refusal ({said})"
        else:
            boot = work / "boot-esp-rollback.log"
            m = re.search(r"^cosmo-upgrade: the ESP on (\S+) is (\S+)'s \(\d+ sectors written\)\r?$",
                          boot.read_text(errors="replace") if boot.exists() else "", re.M)
            ok = rc != 0 and said.startswith(f"{name}: FAIL: esp-rollback") and m is not None
            seen = f"started from the other disk: {m.group(0).strip()}" if ok else f"no such boot ({said})"
        print(f"PROBE: {'PASS' if ok else 'FAIL'} case={a.case} arch={a.arch} mode={mode}: {seen} ({work})")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
