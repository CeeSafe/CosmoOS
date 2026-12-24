#!/usr/bin/env python3
"""The Python port's library, made ready for its package (ports/python/README.md).

    stage.py --installed INSTALL/usr/lib/python3.14 --lib STAGE/usr/lib/python3.14
             --python BUILD_PYTHON PATH=NAME...
    stage.py --makefile BUILD/Makefile

Copies what `make install` put down into the stage, but for what a CosmoOS
system does not run, then compiles every module to an unchecked-hash .pyc,
whose bytes depend on the source alone. What `sysconfig` says of the build
names each PATH of it by its NAME.

With --makefile, before the build: the interpreter is not told where its
sources are, which only one that runs in its build directory needs.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys

# The interpreter's own tests, tkinter with what is written for it, the parts
# that build C extensions, and pip's installer.
LEFT_OUT = {"test", "idlelib", "tkinter", "turtledemo", "turtle.py", "pydoc_data", "ensurepip", "__phello__",
            "lib-dynload"}
VPATH = """-DVPATH='"$(VPATH)"'"""


def leave(top: Path):
    def names(where: str, entries: list[str]) -> list[str]:
        out = [e for e in entries if e == "__pycache__"]
        if Path(where) == top:
            out += [e for e in entries if e in LEFT_OUT or e.startswith("config-")]
        return out
    return names


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--makefile", type=Path)
    ap.add_argument("--installed", type=Path)
    ap.add_argument("--lib", type=Path)
    ap.add_argument("--python")
    ap.add_argument("paths", nargs="*", metavar="PATH=NAME")
    a = ap.parse_args()
    if a.makefile:
        text = a.makefile.read_text()
        if text.count(VPATH) != 1:
            sys.exit(f"stage.py: {a.makefile} does not define VPATH once")
        a.makefile.write_text(text.replace(VPATH, """-DVPATH='""'"""))
        return 0
    if not (a.installed / "os.py").is_file():
        sys.exit(f"stage.py: {a.installed} is not a Python library")
    shutil.copytree(a.installed, a.lib, ignore=leave(a.installed), dirs_exist_ok=True)
    said = sorted(a.lib.glob("_sysconfig*_linux_*"))
    if len(said) != 2:
        sys.exit(f"stage.py: what sysconfig reads is not two files: {said}")
    for f in said:
        text = f.read_text()
        for path, name in sorted((p.split("=", 1) for p in a.paths), key=lambda p: -len(p[0])):
            text = text.replace(path, name)
        f.write_text(text)
    # sys.path names it, and Python looks for it to know where its library is.
    (a.lib / "lib-dynload").mkdir(exist_ok=True)
    (a.lib / "lib-dynload" / "README").write_text("Every extension module of this static Python is built in.\n")
    subprocess.run([a.python, "-m", "compileall", "-q", "--invalidation-mode", "unchecked-hash", "-s",
                    str(a.lib.parents[2]), "-j", "0", str(a.lib)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
