# OpenSSL and Python as packages: the report (2026-12-23)

Branch `python-package`. A system without Python cannot run much of what
servers are administered with. Python's own Linux binary already ran on
CosmoOS; now it installs with `pkg`, for both architectures.

## What changed

- `ports/python`: Python 3.14.8, `python3` and the standard library. One
  static program with every extension module built in.
- `ports/openssl`: OpenSSL 3.5.10, the command as a package of its own, and
  the libraries that Python's `ssl` and `hashlib` need. It trusts the base
  system's bundle of certificate authorities.
- `ports/sqlite` builds a library too, for Python's `sqlite3`.

**To do before a release:** put both archives in this repository's
`pinned-sources` release, as the other ports' are.

## What it does not do

- No extension modules can be loaded, and so no `ctypes`, and from PyPI only
  pure Python. A Python linked dynamically would need the dynamic loader's
  libraries as packages first.
- No pip, `readline`, `bz2`, `lzma`, `zstd` or `tkinter`.
- OpenSSL's digest is the one its project publishes; Python's archive is
  made by GitHub from a tag. No signature was checked.

## Found on the way

- `pkg install python` was silent for minutes: 169 s on x86-64 under QEMU between the last write of the kept
  copy and the first file, and on ARM64 more than the test's 360 s in all. `pkg` read every installed
  package's record again for each of the 1,118 files, to see whether another package owns it. It reads each
  record once now, which takes under 2 s there. Step q of `test-ports` holds it to what it refuses.
- `test-ports`: a line of the kernel's log could come between the answer of `python3 -c` and its newline.

## Tests

`make SELFTEST=0 test-ports`, steps o and y, on an installed system
(`docs/pkg/testing.md`, "test-ports").

- `make SELFTEST=0 test-ports`: PASS on x86-64 and on ARM64, every step. On x86-64 that was before the
  directories went out of OpenSSL and Python (below); steps c, q and y passed again after it.
- Whole boots with four CPUs on both architectures and `make host-test` pass; the kernel's code is as it was.
- Two builds in two directories give the same eleven packages (x86-64). Before, OpenSSL and Python each named the
  directory they were built in; `ports/openssl/buildinf.patch` and `ports/python/stage.py` keep it out.
- The analyser has nothing new to say on either architecture.
