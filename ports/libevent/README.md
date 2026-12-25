# ports/libevent

libevent, the event library `tmux` links (`docs/pkg/design.md`,
"Cross-built ports"). It is not a package of its own.

| Source | Version | SHA-256 |
|---|---|---|
| libevent | 2.1.13 (`libevent-2.1.13-stable.tar.gz`, the project's GitHub release) | `f7e9383b8c0baa81b687e5b5eecc01beefaf1b19b64151d95ed61647fe7a315c` |

`scripts/fetch-pinned.py` fetches it once into `$(PORTS_CACHE)` from the
release, then from the copy in this repository's `pinned-sources` release,
checking the digest whichever served it. The digest was taken from the
file as fetched on 2026-12-23; the release's signature was not checked.

`libevent.mk` runs `configure` through BusyBox's `cc` wrapper and installs
the static libraries and headers into `out/libevent-ARCH/prefix-VERSION`:
no OpenSSL, no samples, no regression tests, no shared library.
