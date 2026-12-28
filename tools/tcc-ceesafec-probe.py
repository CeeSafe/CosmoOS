#!/usr/bin/env python3
"""Prove that the system's C compiler could not build what newer ceesafecs give it
(ports/tcc/gc-sections.patch and immintrin.patch; docs/audit/2026-12-28-ceesafec-0.95.132-report.md).

    tcc-ceesafec-probe.py [--old] [--arch x86_64|aarch64] [--patch gc-sections|immintrin]

Builds TinyCC from the port's archive with the port's patches, to run on this computer and to compile for ARCH, and has
it build a program that needs no library. For gc-sections it links with -Wl,--gc-sections, as ceesafec does; for
immintrin the program adds with a carry as ceesafec's runtime does, through <immintrin.h> on x86-64 alone.
  fixed  it builds it.
  --old  without that one patch it says "unsupported linker option", or that the header is not found, and fails. (On
         AArch64 nothing asks for the header, so there it builds the second program without the patch too.)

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
PROGRAMS = {
    "gc-sections": ("void _start(void) { for (;;); }\n", ["-Wl,--gc-sections"], "unsupported linker option '--gc-sections'"),
    "immintrin": ("""#ifdef __x86_64__
#include <immintrin.h>
unsigned long long sum, rest;
void _start(void) { rest = _addcarry_u64(1, ~0ull, 0, &sum) + _subborrow_u64(1, 0, 0, &sum); for (;;); }
#else
void _start(void) { for (;;); }
#endif
""", [], "include file 'immintrin.h' not found"),
}


def run(*cmd: object, cwd: Path) -> None:
    p = subprocess.run([str(c) for c in cmd], cwd=cwd, text=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT)
    if p.returncode != 0:
        sys.exit(f"{' '.join(str(c) for c in cmd)}:\n{p.stdout[-2000:]}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--patch", choices=PROGRAMS, default="gc-sections")
    a = ap.parse_args()
    mk = (PORT / "tcc.mk").read_text()
    commit = re.search(r"^TCC_COMMIT := (\w+)$", mk, re.M).group(1)
    digest = re.search(r"^TCC_SHA256 := (\w+)$", mk, re.M).group(1)
    patches = re.search(r"^TCC_PATCHES := .*?,([\w. -]+)\)$", mk, re.M).group(1).split()
    program, options, refusal = PROGRAMS[a.patch]
    if f"{a.patch}.patch" not in patches:
        sys.exit(f"tcc.mk has no {a.patch}.patch")
    if a.old:
        patches.remove(f"{a.patch}.patch")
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
        (src / "one.c").write_text(program)
        p = subprocess.run([str(src / name), "-B", str(src), "-nostdlib", "-static", *options, "-o", "one", "one.c"], cwd=src,
                           text=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    said = p.stdout.strip()[-200:] or "nothing"
    refuses = a.old and (a.patch == "gc-sections" or a.arch == "x86_64")
    ok = (p.returncode != 0 and refusal in said) if refuses else (p.returncode == 0 and said == "nothing")
    print(f"PROBE: {'PASS' if ok else 'FAIL'} patch={a.patch} arch={a.arch} mode={'old' if a.old else 'fixed'}: "
          f"status {p.returncode}, said {said}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
