# ports/openssl

OpenSSL: the `openssl` package, its command, and the static libraries that
the `python` port links.

| Source | Version | SHA-256 |
|---|---|---|
| OpenSSL | 3.5.10 (the long-term release line, supported until April 2030) | `809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03` |

`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`). The digest is the one the project publishes
beside the archive on its GitHub release page, and the file's as fetched on
2026-12-23. The signature beside it was not checked.

## The build (`openssl.mk`)

OpenSSL's own `Configure` with BusyBox's `cc` wrapper (a static link).
Left out: shared libraries, loadable modules and engines, which a static
program cannot use; SSL 3, the legacy provider and the weak ciphers;
compression; kernel TLS, QUIC and async jobs; and the locked heap, which
wants a header of Linux's that the musl sysroot does not have. The base
system's own TLS stays mbedTLS (`ports/mbedtls/README.md`).

`cafile.patch`: the certificate authorities are the base system's bundle,
`/etc/ssl/certs/ca-certificates.crt`, in place of `/etc/ssl/cert.pem`.

## The package (`package`)

`/usr/bin/openssl` and `/etc/ssl/openssl.cnf`, the project's own
configuration. A program that links the library needs neither.
