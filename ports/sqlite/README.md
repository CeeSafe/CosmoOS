# ports/sqlite

SQLite's command line, the `sqlite` package: `pkg install sqlite`, then
`sqlite3 FILE`.

| Source | Version | SHA-256 |
|---|---|---|
| SQLite | 3.55.0 (the `version-3.55.0` tag of the project's GitHub mirror) | `6ad9c4e99734c201fb92f59d8866dfd912ec9159c5cb61b07aa9b1c0608e2ec7` |

`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`). GitHub makes the archive from the tag; if it
ever makes other bytes from the same tag, the digest fails and the copy in
`pinned-sources` serves. The digest was taken from the file as fetched on
2026-12-23.

## The build (`sqlite.mk`)

The build host makes the amalgamation, `sqlite3.c` and `shell.c`, with the
small Tcl that SQLite's source carries. BusyBox's `cc` wrapper then compiles
the two for the target (a static link), with full-text search, R-trees,
math functions and the statistics tables, as sqlite.org's own binary has
them. Left out: line editing (no readline), compressed archives (no zlib)
and loadable extensions, which a static program cannot load.

## The package (`package`)

`/usr/bin/sqlite3`, mode 0755. A database can be shared by processes: it
uses the file locks and the shared memory file that write-ahead logging
needs (`docs/compat/linux/design.md`).
