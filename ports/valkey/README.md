# ports/valkey

Valkey, the `valkey` package: the BSD-licensed server that continues Redis
7.2 and speaks its protocol, so Redis's clients work with it.

    pkg install valkey
    cp /usr/share/svc/valkey /etc/svc/ && svc start valkey
    valkey-cli ping

| Source | Version | SHA-256 |
|---|---|---|
| Valkey | 9.2.2 (the `9.2.2` tag of the project's GitHub repository) | `3f9c5968701a17f16497f77396e2d1ea658c65533a455a0584d7d93fb6c072c8` |

`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`); what `ports/sqlite/README.md` says of archives
GitHub makes from a tag holds here too. The digest was taken from the file
as fetched on 2026-12-23.

## The build (`valkey.mk`)

Valkey's own Makefile through BusyBox's `cc` wrapper (a static link), with
the libraries its source carries. musl's allocator serves in place of
jemalloc, and Lua scripting is built in: `static-lua.patch` finds it by its
name, where Valkey asks the dynamic loader a static program does not have.
There is no TLS, which needs OpenSSL: for another machine, use an ssh tunnel.

## The package (`package`)

- `valkey-server`, `valkey-cli` and `valkey-benchmark` in `/usr/bin`.
- `/etc/valkey.conf`: this machine only (127.0.0.1), an append-only file
  synced once a second in `/var/lib/valkey`. The package owns it and an
  upgrade replaces it, so settings of your own go in a file of your own,
  which `include`s this one.
- `/etc/valkey-start`, which makes the data directory, and
  `/usr/share/svc/valkey`, a service that keeps no privilege. It runs once
  it is copied to `/etc/svc`.
