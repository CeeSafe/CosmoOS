#!/usr/bin/env python3
"""desktop-c.py -- the C of one of the desktop's programs, as the pinned ceesafec makes it (ports/desktop/desktop.mk).

    desktop-c.py PACKAGE CEEUI OUT
    desktop-c.py --link CEEUI          only makes CEEUI the one that the packages of desktop/ are built with

PACKAGE is the program's directory under desktop/, CEEUI the unpacked CeeUI that it is drawn with, and OUT the directory
that gets the C, and nothing beside it. Two builds, one for each architecture, may come here at the same time, and one may
be compiling what another makes: they take turns, a file is put in its place whole, and one that is the same is left as it
is.
"""
import fcntl
import importlib.util
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def pinned_ceesafec() -> str:
    spec = importlib.util.spec_from_file_location("cee_gen", ROOT / "scripts" / "cee-gen.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.ceesafec()


def files_of(directory: Path) -> set[Path]:
    return {p.relative_to(directory) for p in directory.rglob("*") if p.is_file()}


def link_ceeui(place: Path, ceeui: Path):
    """The packages name CeeUI by out/desktop/ceeui (their ceesafe.toml); an older tree here may have used another one."""
    link = place / "ceeui"
    if link.resolve() != ceeui / "ceeui":
        fresh = place / ".ceeui-link"
        fresh.unlink(missing_ok=True)
        fresh.symlink_to(os.path.relpath(ceeui / "ceeui", place))
        fresh.replace(link)


def main() -> int:
    only_link = sys.argv[1] == "--link"
    ceeui = Path(sys.argv[2]).resolve()
    place = ROOT / "out" / "desktop"
    place.mkdir(parents=True, exist_ok=True)
    with open(place / ".making", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        link_ceeui(place, ceeui)
        if only_link:
            return 0
        package, out, exe = ROOT / "desktop" / sys.argv[1], Path(sys.argv[3]).resolve(), pinned_ceesafec()
        out.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".new-", dir=out.parent) as temp:
            done = subprocess.run([exe, "build", "--offline", "--emit", "c", "-o", temp], cwd=package, text=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if done.returncode:
                sys.exit("\n".join(done.stdout.splitlines()[-40:]))
            made = {p for p in files_of(Path(temp)) if p.suffix in (".c", ".h")}
            for p in files_of(out) - made:
                (out / p).unlink()
            for p in sorted(made):
                target = out / p
                if not target.is_file() or target.read_bytes() != (Path(temp) / p).read_bytes():
                    target.parent.mkdir(parents=True, exist_ok=True)
                    (Path(temp) / p).replace(target)
        os.utime(out / "main.c")  # as new as this run, for make
    return 0


if __name__ == "__main__":
    sys.exit(main())
