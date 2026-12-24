# ports/python

Python: the `python` package, `/usr/bin/python3` and the standard library in
`/usr/lib/python3.14`.

| Source | Version | SHA-256 |
|---|---|---|
| CPython | 3.14.8 (the `v3.14.8` tag of the project's GitHub repository) | `43b34b293476c1520636c5fdf809db62b29b9f8290cd1cf92770596d78e73320` |

`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`). GitHub makes the archive from the tag; if it
ever makes other bytes from the same tag, the digest fails and the copy in
`pinned-sources` serves. The digest was taken from the file as fetched on
2026-12-23.

## The build (`python.mk`)

Two builds of one source. The build host's own Python, of the same version,
comes first, because a cross build runs it. Then the target's, with BusyBox's
`cc` wrapper: a static program with every extension module built in, and
zlib, OpenSSL, SQLite and ncurses linked.

Left out:

- What a static program cannot do: loading extension modules (`*.so`), so a
  package from PyPI has to be pure Python; and `ctypes`.
- What has no library here: `readline`, `bz2`, `lzma`, `compression.zstd`,
  `dbm.gnu`, `tkinter` with IDLE and `turtle`.
- `ensurepip`, and with it `python3 -m venv`'s pip (`--without-pip` works).
- The interpreter's own tests.

`stage.py` takes the package's files from what `make install` puts down and
compiles every module ahead of time. The compiled files are not checked
against their sources at run time (`unchecked-hash`): the package's digests
hold both, and a user who cannot write `/usr/lib` would otherwise compile
them at every start. After editing a module there, run
`python3 -m compileall -f` on it.

## Tests

`make SELFTEST=0 test-ports`, step y (`tests/pyport/check.py`).
