# cosmo-install fails at the ESP copy since 256 KiB blkctl commands, 2026-12-20

`c423d30b` (#588, 2026-12-15) raised `COSMO_BLKCTL_IO_MAX` to 256 KiB.
`cosmo-install` reads the ESP in chunks of that size and `blkdevs.c` reads
up to it, but both kept a 64 KiB result buffer; blkctl returns a result
whole or not at all, so every install stopped at `cosmo-install: copying
the EFI system partition: Result out of range` (ERANGE). Found by `make
SELFTEST=0 test-ports` on main `3424b37f`.

Fix: both result buffers are `COSMO_BLKCTL_IO_MAX`
(`userland/system/cosmo-install.c`, `userland/system/blkdevs.c`; no C
lines added).

## Tests

On the mini: `make SELFTEST=0 ARCH=x86_64 BUILD=debug test-ports`, on main
FAIL at install (`install-status=1`, ERANGE); with the fix (`35aaed07`)
PASS: install 20.8 s, ESP byte for byte, steps a, c, g, b, s, z.

The same run's probe: the target's own `ssh` to its own sshd over
loopback printed the command's output and exited 0 (backlog NET-25: not
seen again; `scp` over loopback not yet retried).
