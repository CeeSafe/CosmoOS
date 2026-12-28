#!/usr/bin/env python3
"""The Perl port's files, made ready for its package (ports/perl/README.md).

    stage.py --installed INSTALL --stage STAGE

Copies the scripts and the library that `make install` put down, but for what
a CosmoOS system has no use for, and has perl's record of its own build
(`use Config`) name the system's compiler in place of the build machine's.
"""
import argparse
from pathlib import Path
import re
import shutil
import sys

# The headers for extensions, which a static perl cannot load.
LEFT_OUT = {"CORE"}
# The manual, but for the page that `use diagnostics` reads.
KEPT_POD = {"perldiag.pod"}
# What perl says it was built with: the names those tools have on the system.
TOOLS = {"ar": "ar", "cc": "cc", "ld": "cc", "cpp": "cc -E", "cpprun": "cc -E", "cppstdin": "cc -E", "nm": "nm",
         "ranlib": "ranlib", "objdump": "objdump", "readelf": "readelf", "host_cc": "cc", "config_args": ""}


def left(top: Path):
    def names(where: str, entries: list[str]) -> list[str]:
        here = Path(where)
        return [e for e in entries if (here == top and e in LEFT_OUT) or e.endswith((".a", ".ld", ".bs")) or
                e.endswith(".pod") and e not in KEPT_POD]
    return names


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--installed", type=Path, required=True)
    ap.add_argument("--stage", type=Path, required=True)
    a = ap.parse_args()
    lib = Path("usr/lib/perl5")
    if not (a.installed / lib / "POSIX.pm").is_file():
        sys.exit(f"stage.py: {a.installed} is not a whole Perl library")
    shutil.copytree(a.installed / lib, a.stage / lib, ignore=left(a.installed / lib), dirs_exist_ok=True)
    for script in sorted((a.installed / "usr/bin").iterdir()):
        if not script.name.startswith("perl5") and script.name != "perl":
            shutil.copy2(script, a.stage / "usr/bin" / script.name)
    for name, form in (("Config.pm", r"^    {} => '[^'\n]*'"), ("Config_heavy.pl", r"^{}='[^'\n]*'")):
        path = a.stage / lib / name
        path.chmod(0o644)
        text = path.read_text()
        for tool, value in TOOLS.items():
            text = re.sub(form.format(tool), lambda m: m[0].split("'", 1)[0] + f"'{value}'", text, flags=re.M)
        text = re.sub(r" -ffile-prefix-map=[^ ']*", "", text)
        path.write_text(text)
    for path in (a.stage / "usr").rglob("*.p[lm]"):
        if str(a.installed.parent).encode() in path.read_bytes():
            sys.exit(f"stage.py: {path} names the build's directory")
    return 0


if __name__ == "__main__":
    sys.exit(main())
