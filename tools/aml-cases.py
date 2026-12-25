#!/usr/bin/env python3
"""Compile the ACPI source that tests/host/test_aml.c runs, and check what it expects against ACPICA.

    aml-cases.py [--check]

Every tests/host/aml/NAME.asl becomes tests/host/aml/NAME.h, the table's bytes, with Intel's `iasl`; `acpiexec`
runs its MAIN, where it has one, which has to answer 0: what the test expects of the kernel's interpreter is what ACPICA does.
With --check nothing is written, and a header that is not its source's is an error. Both programs are in
Debian's and Ubuntu's acpica-tools; the tests themselves need neither.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parents[1] / "tests" / "host" / "aml"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    bad = 0
    for asl in sorted(HERE.glob("*.asl")):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / asl.stem
            p = subprocess.run(["iasl", "-p", str(out), str(asl)], capture_output=True, text=True)
            if p.returncode != 0:
                print(p.stdout + p.stderr)
                return 1
            aml = out.with_suffix(".aml")
            run = "" if "Method (MAIN)" not in asl.read_text() else subprocess.run(["acpiexec", "-b", "execute \\MAIN;execute \\LAST;quit", str(aml)],
                                 capture_output=True, text=True, timeout=60).stdout
            said = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", run)]
            if run and (not said or said[0] != 0):
                print(f"{asl.name}: ACPICA answers {said[:1] or 'nothing'}, checks that fail: {said[1:]}")
                bad = 1
            data = bytearray(aml.read_bytes())
            data[32:36] = bytes(4)  # the compiler's version
            data[9] = 0
            data[9] = -sum(data) & 0xFF
        rows = [", ".join(f"0x{b:02x}" for b in data[i:i + 20]) for i in range(0, len(data), 20)]
        text = (f"/* {asl.stem}.h - {asl.name}, compiled (tools/aml-cases.py). */\n"
                f"static const unsigned char aml_{asl.stem}[] = {{\n    " + ",\n    ".join(rows) + ",\n};\n")
        header = asl.with_suffix(".h")
        if a.check:
            if not header.exists() or header.read_text() != text:
                print(f"{header.name} is not what {asl.name} makes")
                bad = 1
        else:
            header.write_text(text)
        print(f"{asl.name}: {len(data)} bytes")
    return bad


if __name__ == "__main__":
    sys.exit(main())
