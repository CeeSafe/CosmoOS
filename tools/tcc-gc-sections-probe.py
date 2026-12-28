#!/usr/bin/env python3
"""Prove that the system's C compiler refused the option that newer ceesafecs link their programs with
(ports/tcc/gc-sections.patch; docs/audit/2026-12-28-ceesafec-0.95.132-report.md).

    tcc-gc-sections-probe.py [--old] [--arch x86_64|aarch64]

Builds TinyCC from the port's archive with the port's patches, to run on this computer and to compile for ARCH, and has
it link a program that needs no library with -Wl,--gc-sections, as ceesafec does.
  fixed  it links it.
  --old  without that one patch it says "unsupported linker option" and fails.

The build is in a throwaway directory. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ports" / "tcc"
PATCH = "gc-sections.patch"


def run(*cmd: object, cwd: Path) -> None:
    p = subprocess.run([str(c) for c in cmd], cwd=cwd, text=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT)
    if p.returncode != 0:
        sys.exit(f"{' '.join(str(c) for c in cmd)}:\n{p.stdout[-2000:]}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    a = ap.parse_args()
    mk = (PORT / "tcc.mk").read_text()
    commit = re.search(r"^TCC_COMMIT := (\w+)$", mk, re.M).group(1)
    digest = re.search(r"^TCC_SHA256 := (\w+)$", mk, re.M).group(1)
    patches = re.search(r"^TCC_PATCHES := .*?,([\w. -]+)\)$", mk, re.M).group(1).split()
    if PATCH not in patches:
        sys.exit(f"tcc.mk has no {PATCH}")
    if a.old:
        patches.remove(PATCH)
    tar = ROOT / ".cache" / "ports" / f"tinycc-{commit}.tar.gz"
    tar.parent.mkdir(parents=True, exist_ok=True)
    run(sys.executable, ROOT / "scripts" / "fetch-pinned.py", tar, digest,
        f"https://github.com/TinyCC/tinycc/archive/{commit}.tar.gz", cwd=ROOT)
    with tempfile.TemporaryDirectory(prefix="tcc-probe-") as d:
        src = Path(d)
        run("tar", "-xzf", tar, "--strip-components=1", cwd=src)
        for patch in patches:
            run("git", "apply", "-p1", PORT / patch, cwd=src)
        run("./configure", "--config-bcheck=no", "--config-backtrace=no", cwd=src)
        name = "x86_64-tcc" if a.arch == "x86_64" else "arm64-tcc"
        run("make", "-s", name, cwd=src)
        (src / "one.c").write_text("void _start(void) { for (;;); }\n")
        p = subprocess.run([str(src / name), "-B", str(src), "-nostdlib", "-static", "-Wl,--gc-sections", "-o", "one", "one.c"], cwd=src, text=True,
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    said = p.stdout.strip()[-200:] or "nothing"
    ok = (p.returncode != 0 and "unsupported linker option '--gc-sections'" in said) if a.old else (p.returncode == 0 and said == "nothing")
    print(f"PROBE: {'PASS' if ok else 'FAIL'} arch={a.arch} mode={'old' if a.old else 'fixed'}: status {p.returncode}, said {said}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
