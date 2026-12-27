#!/usr/bin/env python3
"""mkbootarchive.py [--strip OBJCOPY] [--list-key KEY] OUTPUT.tar NAME=PATH|NAME@TARGET|NAME/=DIR ...

Write a reproducible ustar archive for the kernel's boot archive parser
(kernel/core/bootarchive.cee). Entries are written in the order given, so
the caller controls module load order. Every field that could vary
between builds is fixed: mode 0644, uid/gid 0, mtime 0, no user or group
names, no prefix. Names are limited to 100 bytes. NAME=PATH is a regular
file with PATH's bytes; NAME@TARGET (roadmap M3) a symbolic link whose
target, at most 100 bytes, is TARGET (ustar type 2, no data). NAME/=DIR
(roadmap 1.2 A1) is every regular file under DIR, as NAME/<its path under
DIR>, in sorted order so the archive stays reproducible: a tree whose
files are known only once it is built (a sysroot's headers).

--strip OBJCOPY leaves the debug sections of each program and library out:
nothing on the system reads them, and they are half of it. A file that is
signed, as a kernel module is, stays as it is.

--list-key KEY adds `programs`, the signed list of the files (docs/kernel/
security/design.md, "Signed programs"): a line for each as a package's
manifest has it, and the security version of the system they are of.
"""

import hashlib
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import modsign  # noqa: E402

BLOCK = 512
PROTOCOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "boot", "protocol", "cosmoboot.h")


def signed_list(files, key):
    """files: (name, bytes) of each regular file."""
    with open(PROTOCOL) as f:
        floor = int(re.search(r"^#define COSMO_SECURITY_VERSION (\d+)", f.read(), re.M)[1])
    text = f"name: cosmoos\nfloor: {floor}\n" + "".join(
        f"file: {n} 0644 {len(data)} {hashlib.sha512(data).hexdigest()}\n" for n, data in files if " " not in n)
    return modsign.signed(text.encode("ascii"), key)


def octal(value, width):
    return ("%0*o" % (width - 1, value)).encode("ascii") + b"\0"


def header(name, size, link=None):
    name_b = name.encode("ascii")
    if len(name_b) > 100:
        raise SystemExit(f"mkbootarchive: name too long (>100 bytes): {name}")
    if name.startswith("/") or ".." in name.split("/"):
        raise SystemExit(f"mkbootarchive: name rejected: {name}")
    h = bytearray(BLOCK)
    h[0:len(name_b)] = name_b
    h[100:108] = octal(0o644, 8)
    h[108:116] = octal(0, 8)
    h[116:124] = octal(0, 8)
    h[124:136] = octal(size, 12)
    h[136:148] = octal(0, 12)
    h[148:156] = b"        "
    h[156] = ord("0") if link is None else ord("2")
    if link is not None:
        link_b = link.encode("ascii")
        if not link_b or len(link_b) > 100:
            raise SystemExit(f"mkbootarchive: link target rejected: {name} -> {link}")
        h[157:157 + len(link_b)] = link_b
    h[257:263] = b"ustar\0"
    h[263:265] = b"00"
    chksum = sum(h)
    h[148:156] = ("%06o" % chksum).encode("ascii") + b"\0 "
    return bytes(h)


def shipped(path, strip):
    """The file's bytes as the archive has them."""
    with open(path, "rb") as f:
        data = f.read()
    if strip and data[:4] == b"\x7fELF" and not data.endswith(b"COSMOSIG"):
        with tempfile.NamedTemporaryFile() as t:
            subprocess.run([strip, "--strip-debug", path, t.name], check=True)
            with open(t.name, "rb") as f:
                data = f.read()
    return data


def add_file(name, path, seen, chunks, files, strip=None):
    add_bytes(name, shipped(path, strip), seen, chunks, files)


def add_bytes(name, data, seen, chunks, files):
    if name in seen:
        raise SystemExit(f"mkbootarchive: duplicate entry {name}")
    seen.add(name)
    files.append((name, data))
    chunks.append(header(name, len(data)))
    chunks.append(data)
    chunks.append(b"\0" * ((-len(data)) % BLOCK))


def tree_files(top):
    """Every regular file under top, as paths relative to it, sorted; a symbolic link is refused."""
    out = []
    for dirpath, dirnames, filenames in os.walk(top):
        dirnames.sort()
        for n in filenames:
            full = os.path.join(dirpath, n)
            if os.path.islink(full) or not os.path.isfile(full):
                raise SystemExit(f"mkbootarchive: not a regular file in a tree entry: {full}")
            out.append(os.path.relpath(full, top).replace(os.sep, "/"))
    return sorted(out)


def main(argv):
    key = strip = None
    if argv[1:2] == ["--strip"]:
        strip = argv[2]
        argv = argv[:1] + argv[3:]
    if argv[1:2] == ["--list-key"]:
        key = argv[2]
        argv = argv[:1] + argv[3:]
    if len(argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    out = argv[1]
    seen = set()
    chunks, files = [], []
    for spec in argv[2:]:
        eq, at = spec.find("="), spec.find("@")
        if at >= 0 and (eq < 0 or at < eq):
            name, link = spec.split("@", 1)
            if name in seen:
                raise SystemExit(f"mkbootarchive: duplicate entry {name}")
            seen.add(name)
            chunks.append(header(name, 0, link))
            continue
        if eq < 0:
            raise SystemExit(f"mkbootarchive: expected NAME=PATH or NAME@TARGET, got {spec}")
        name, path = spec.split("=", 1)
        if name.endswith("/"):
            if not os.path.isdir(path):
                raise SystemExit(f"mkbootarchive: {name}= wants a directory, got {path}")
            for rel in tree_files(path):
                add_file(name + rel, os.path.join(path, rel), seen, chunks, files, strip)
            continue
        add_file(name, path, seen, chunks, files, strip)
    if key:
        # A CD's copy of the live disk is no file of a system.
        add_bytes("programs", signed_list([f for f in files if not f[0].startswith("bootvol/")], key), seen, chunks, files)
    chunks.append(b"\0" * (2 * BLOCK))
    blob = b"".join(chunks)
    tmp = out + ".tmp"
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(tmp, "wb") as f:
        f.write(blob)
    os.replace(tmp, out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
