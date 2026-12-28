#!/usr/bin/env python3
"""all.py - the desktop's programs built for this computer and tested on it (make test-desktop-host;
docs/desktop/testing.md): the tests of each package of desktop/ (ceesafec test), and then the desktop and its three
programs, drawn into memory, by clients and pictures (the other files here). The five test files run at the same time."""
import argparse
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
DESKTOP = HERE.parent.parent / "desktop"
PROGRAMS = {"session": "cosmo-desktop", "terminal": "cosmo-terminal", "files": "cosmo-files", "settings": "cosmo-settings"}
T0 = time.monotonic()


def run(name, argv, **more):
    p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", **more)
    print(p.stdout, end="" if p.stdout.endswith("\n") or not p.stdout else "\n", flush=True)
    if p.returncode != 0:
        print(f"test-desktop-host: {name}: FAIL ({p.returncode})", flush=True)
    return p.returncode == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ceesafec", default="ceesafec")
    ap.add_argument("--inter", required=True, help="Inter's variable font")
    ap.add_argument("--mono", required=True, help="JetBrains Mono's variable font")
    ap.add_argument("--lxwin", help="tests/linux/lxwin.c built, where this computer runs it")
    ap.add_argument("--workdir", required=True)
    args = ap.parse_args()
    work = Path(args.workdir).resolve()
    fonts = work / "fonts"
    fonts.mkdir(parents=True, exist_ok=True)
    shutil.copy(args.inter, fonts / "Inter.ttf")
    shutil.copy(args.mono, fonts / "JetBrainsMono.ttf")
    built = {name: str(work / name) for name in PROGRAMS.values()}
    first = [(f"{p.parent.name}'s own tests", [args.ceesafec, "test", "--offline"], p.parent) for p in sorted(DESKTOP.glob("*/ceesafe.toml"))
             if any("@test" in f.read_text() for f in p.parent.rglob("*.cee"))]
    first += [(f"building {name}", [args.ceesafec, "build", "--offline", "-o", built[name]], DESKTOP / package)
              for package, name in PROGRAMS.items()]
    with ThreadPoolExecutor(os.cpu_count() or 1) as pool:
        if not all(list(pool.map(lambda t: run(t[0], t[1], cwd=t[2]), first))):
            return 1
    desktop, faces = built["cosmo-desktop"], str(fonts)
    tests = [["desktop_test.py", desktop, faces]]
    tests += [[f"{name}_test.py", built[f"cosmo-{name}"], desktop, faces] for name in ("terminal", "files", "settings")]
    tests.append(["linux_test.py", args.lxwin or "none", desktop, faces, *([] if args.lxwin else ["launcher", "menu"])])
    with ThreadPoolExecutor(min(len(tests), os.cpu_count() or 1)) as pool:
        good = all(list(pool.map(lambda t: run(t[0], [sys.executable, str(HERE / t[0]), *t[1:]]), tests)))
    print(f"test-desktop-host: {'PASS' if good else 'FAIL'} in {time.monotonic() - T0:.1f}s")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
