# Package system: testing

Constitution section 57 (every subsystem tested where it runs) and
section 61 (formats are ABI: they are tested with fixtures, good and
bad).

| Level | What | How to run |
|---|---|---|
| Host, parsers | `tests/host/test_pkg.c` over `pkg/pkgparse.cee` (the decoders, in CeeSafe, held to the digest recorded from the C they replaced, `0xced1250ae40a6b1c`), `manifest.c`, `tar.c` under ASan/UBSan | `make host-test` |
| Host, the packer | `pkgpack`, built for the host with ASan/UBSan (`tests/host/test_pkgpack.py`): the same bytes as `tools/pkgbuild.py pack` for files, libraries, modes and dependencies; what neither the format nor the rules on paths allow refused, with nothing written; 150 damaged ELF files; a new key. `tests/host/test_ports_tree.py`: the recipes built on the system name the versions and digests that the makefiles pin | `make host-test` |
| Host, crypto | the SHA-512 and Ed25519 code `pkg` links is the kernel's, covered by `test_crypto` | `make host-test` |
| Host, reproducibility | `INDEX`, `hello-1.1.cpk`, `fortune-1.0.cpk`, `pkg.elf` byte-identical across two builds | `make reproducible` |
| Target, scripted | the package section of `/etc/rc.test` (self-test builds) | `make test` |
| Target, interactive | the harness types `pkg install hello && hello && pkg list` at the prompt (every build) | `make test`, `make BUILD=release test` |
| Serial-log markers | `PKGTEST_MARKERS` in `tests/boot/run_boot_test.py` (self-test builds) | `make test` |
| Host, the HTTPS client | `cosmo-fetch` against local TLS servers (`ports/mbedtls/README.md`, "Tested by") | `make host-test-fetch` |
| Target, transactions | an install and an upgrade killed between two packages, `pkg rollback`, the space refusal, on the installed system (below) | `make BUILD=release test-pkgtx` (run by `test-upgrade`) |
| Target, network repositories | the installed system against repositories this harness serves over HTTPS (below) | `make BUILD=release test-pkg-net` |

## `test_pkg`

Versions: parsing (`1.2.3-4`, `0`, rejections of empty, `1.`, `a.b`,
`1-`, nine components), comparison (`1.0` = `1.0.0`, `1.10` > `1.9`,
revisions, `2` > `1.99.99`). Constraints: every operator with and
without spaces, rejections (`Bad`, `x ~ 1`, `x >= `, trailing text),
satisfaction for `>=`, `=`, `<`. Names: valid and invalid. Paths: the
allowed and every forbidden shape (absolute, `..`, `.`, `//`, trailing
`/`, empty, a space, the four forbidden prefixes). Manifest: a valid
one with one dependency and one file; rejections for `../x`, a missing
version, a bad checksum, an unknown key, a missing field, a line without
a colon (the error names the line). Index: two stanzas parsed with
sizes and checksums; rejections for a `file` with `/` and a stanza
without `file`. Tar: a two-member archive built in memory (manifest and
a 600-byte file) read back with names, sizes, modes and data; a flipped
header byte is a checksum error; data cut short is an error; a 100-byte
buffer is `truncated`. Hex: decode, rejections, encode.

## The repository under test

`make ports` builds `hello` 1.0 and 1.1, `fortunes` 1.0 (a data file)
and `fortune` 1.0 (depends on `fortunes >= 1.0`); with `SELFTEST=1` the
builder adds `badsig-1.0.cpk` (a manifest byte flipped after signing) and
`badsum-1.0.cpk` (valid, but its `INDEX` stanza carries a `sha512` of
zeros). The boot archive carries them as `repo/*`, so the target sees
`/boot/repo`, and `/etc/pkg/repos.conf` names it.

## `/etc/rc.test`, package section

Straight-line shell; each failed check sets `FAILS=1`, and the script
ends with `SHTEST: PASS` or `SHTEST: FAIL n`. In order: `pkg update`;
`pkg install fortune` (pulls `fortunes` first); `fortune` runs; `pkg
list`; `pkg info fortune`; `pkg verify`; `pkg install badsig` must fail
(its stderr is shown); `pkg install badsum` must fail; `pkg install
hello=1.0`; `hello` prints `hello, world (hello 1.0)`; `pkg upgrade`;
`hello` prints `hello, world (hello 1.1)`; `pkg remove fortunes` must
fail (`fortune depends on it`); `pkg remove fortune`; `pkg remove
fortunes`; `fortune` is now not found; `pkg remove hello`; then the
resolver: `pkg install demo-a demo-b` (`demolib >= 2` and `< 3`) must
pick `demolib` 2.5 (`pkg info demolib` shows `installed: 2.5`), the three
are removed, `pkg install demo-b demo-a` must pick 2.5 again
(`/usr/share/demolib/VERSION` reads `2.5`), removed again; `pkg list`.

The harness requires these lines in self-test builds
(`PKGTEST_MARKERS`):

| Marker | From |
|---|---|
| `pkg: index updated: N packages` | `pkg update` |
| `pkg: installing fortunes-1.0`, `pkg: installing fortune-1.0` | the dependency closure, in order |
| `bad signature` or `unknown signing key` | `badsig` refused |
| `checksum does not match the index` | `badsum` refused |
| `hello, world (hello 1.0)`, then `hello, world (hello 1.1)` | install of a pinned version, then `upgrade` |
| `pkg: fortunes: fortune depends on it` | removal refused |
| `pkg: verify: 0 problems` | `verify` |
| `installed: 2.5`, then `2.5` | order-independent resolution (`demo-a`/`demo-b` in both orders) |

## `test_pkg`: the index header, freshness and `repos.conf`

Time: `1970-01-01T00:00:00Z` is 0, two dates round-trip (one a leap day),
and seven malformed forms are refused (February 29 of 2026, a space for
`T`, no `Z`, month 13, hour 24, before 1970, an offset). Header: an index
with one is parsed with its serial and a 30-day validity, its packages
intact; `index_header_parse` reads the header of an index whose next line
is broken, which `index_parse` refuses naming line 5; refused are a
serial of 0, one with a leading zero, a missing `published`, a bad
`expires`, a repeated `serial`, a package key in the header and a header
key in a package stanza. `index_fresh`: accepted within the validity with
no serial before, the same serial and a lower one; refused a higher last
serial (`older than 8`), the expiry itself (-2, which `pkg update`
words as one sentence), a clock one second before publication, a 91-day
validity (a 90-day one is accepted), an empty one, and no header. `repo_parse`:
the bare-directory form (`local`, then `local2`, trailing `/` dropped), an
https URL, a pin, `insecure` on http, a `file:///` URL; refused are http
without `insecure`, a bad name, `ftp://`, a short pin, a pin of another
hash, an unknown option, `insecure` on `file://`, a name alone, a relative
directory and a pin on http.

## Shared libraries (roadmap 1.1 P4)

`/etc/rc.test` in every debug boot: `pkg install demo-d` (requires
`libcosmo-missing.so`) is refused; `demo-c` (requires `libdemo.so`) is
refused, `pkg install -n libdemo demo-c` passes (the dry run counts
libdemo's libraries), then demo-c is installed after `libdemo`; `pkg remove libdemo` is refused
while `demo-c` requires it, and so is `pkg install
/boot/tests/pkg/libdemo-2.0.cpk` (a package file outside the repository,
debug builds only: libdemo 2.0, which no longer provides `libdemo.so`);
`pkg remove -n demo-c libdemo` passes; both are removed in order; `busybox-dyn` is
installed from the repository, runs (`busybox-dyn package ok`) and is
removed. The harness requires each message (`PKGTEST_MARKERS`).
`test_pkgbuild_libs` (`make host-test`) reads `DT_SONAME` and `DT_NEEDED`
from a library and a program lld links for the purpose, and checks the
builder refuses what `pkg` would not parse: a `DT_NEEDED` without `.so`,
a 64-byte soname, 33 `provides` (a 63-byte one and 32 are accepted).

## `test-pkg-net`

`tests/boot/pkgnet_test.py` (roadmap 1.1 P6's acceptance; CI job
`pkg-net`, both architectures, `BUILD=release`). The live image installs
itself on a blank disk; the installed system boots on QEMU user
networking. The harness serves repositories over HTTPS from the host
(`tests/boot/tlstest.py`), with a test CA and certificates made for the
run; the guest appends the CA, fetched over plain HTTP, to its
`/etc/ssl/certs/ca-certificates.crt` for this boot only. Each served
`INDEX.90` and `INDEX` is the build's `INDEX` (`make ports`, signed with
`PKGSIGN_KEY`) made into a network index by `pkgbuild.py publish`, for 90
and 30 days with one serial as `scripts/publish-repo.py` makes them;
`repos.conf` is rewritten for each step. In order:

| Step | What | Required |
|---|---|---|
| c | `pkg update` against the same repository behind an untrusted CA's certificate, an expired one and one for another name | exit 3; `cosmo-fetch`'s `the server's certificate is not accepted:` with mbedTLS's reason; `pkg: bad: INDEX refused (above); nothing read from it`; the server logged no request |
| a | `priv -d sys_admin` `pkg update`, `search`, `info`, then `install` | the first three exit 0 (the header line `serial 10`, expiring 90 days after its publication: `INDEX.90`'s), `install` exits 1 naming the privilege |
| a | `pkg update && pkg install hello && hello` (serial 10, hello 1.0 alone) | `pkg: fetching hello-1.0.cpk from test`, `hello, world (hello 1.0)`; the server saw `GET /repo/INDEX.90` then `/repo/hello-1.0.cpk` |
| f | serial 11 served (hello 1.0 and 1.1): `pkg update && pkg upgrade && hello` | `pkg: 1 package upgraded`, `hello, world (hello 1.1)` |
| f | a second repository nothing answers for (port 9) | `pkg update` exit 0, `pkg: gone: not reached; its last index is kept`, `from 1 of 2 repositories` |
| d | the serial-10 index served again; then serial 12, published 40 days ago, valid 7 | each exit 3: `serial 10 is older than 11 ... (a replayed index)`; `the index (serial 12) expired at T, so the repository must be signed again by its publisher before pkg update accepts it; the stored index is unchanged` with T the expiry; `pkg info hello` still shows 1.1 available and the stored index is serial 11 |
| d | serial 12 as `INDEX` alone (a publisher before v1.0.7) | exit 0, `pkg: test: no INDEX.90; reading INDEX`, the 30-day expiry; the server saw `INDEX.90` (404) then `INDEX` |
| b | repository `tam` whose `hello-1.1.cpk` has one byte changed: `pkg update && pkg install --reinstall hello` | exit 3, `checksum does not match the index`; `hello` still 1.1 and `pkg verify` 0 problems |
| b | repository `other`, its `INDEX` signed by a key made for the run | `pkg update` exit 3, `unknown signing key ... (not in /etc/pkg/keys)` |
| e | `cosmo-upgrade --check` against a served `LATEST` (v9.9.9, then the running release), with every privilege dropped too; `--check --fetch` of this build's release set; a set whose `SHA256SUMS` changed | newer, then up to date; the set fetched (`SHA256SUMS`, `.sig`, then the four files) and already current; `bad signature`, nothing more fetched |
| g | the installer's `repos.conf` and the default release index, against `https://ceesafe.github.io/CosmoOS/` (three attempts: the runner's internet) | `pkg update` exit 0 `from 2 repositories` with the published header (`INDEX.90` once the site has it; until the first publication after v1.0.7, `INDEX` by the fallback); `cosmo-upgrade --check` names the published `LATEST` |

## `test-ports`

`tests/boot/ports_test.py`, roadmap 1.3 R3's acceptance (`docs/pkg/design.md`,
"Cross-built ports"). `make SELFTEST=0 test-ports` runs it on a debug
build without boot-time self-tests. It needs a debug kernel because the
Linux personality's lines for the calls it lacks are DEBUG; a release
kernel would make step z pass without looking. `SELFTEST=0` gives the
build its own tree, `out/ARCH-debug-noselftest` (`build/config.mk`).

The live image installs itself on a blank disk. The installed system then
boots on QEMU user networking with its ssh port forwarded to the host.
The harness serves the ports repository (`make server-ports`'s, made a
network one by `pkgbuild.py publish` as `test-pkg-net` does) over HTTPS
with the test CA (`tests/boot/tlstest.py`), and `repos.conf` names only
it. Programs that need a terminal run in an ssh session under a host pty
(`pty_keys`: raw keys, with Enter as CR, since nano reads LF as ^J,
Justify), with `TERM=xterm-256color`. The host needs OpenSSH's clients
and, for step t, an `rsync`: macOS has one, the CI image has Debian's
(`ci/Dockerfile`), and on Debian or Ubuntu it is the package `rsync`.

| Step | What | Required |
|---|---|---|
| a | `pkg update && pkg install nano` | exit 0; `pkg: fetching nano-9.3.cpk from ports`; `pkg: installing nano-9.3 (N files)`; the server saw the package fetched |
| c | `pkg install curl`; `curl -fsS` of a file the harness made for the run, over HTTPS; the same from a server whose certificate another CA signed | installed; the file's bytes, and the server saw the request; exit 60 from the other server, which received no request |
| g | `pkg install git`; `git clone` over HTTPS of a two-commit repository the harness makes and serves as files (git's dumb HTTP protocol); a commit in the clone; `git fsck` | installed; the README and head commit the served repository's, 2 commits; then 3, the new subject, fsck clean |
| b | `nano /root/ports-note.txt` in the session: a line typed, ^O and Enter, ^X; then `cat` of the file | nano's title bar (`GNU nano 9.3`), `Wrote 2 lines`; the file holds the line (read again over a second ssh command) |
| s | `pkg install openssh-server`; `svc start sshd`; from the host a key login, `ssh -W 127.0.0.1:22` through it, and `scp` of 200000 bytes there and back; on the target its own `ssh-keygen` (a key, its fingerprint) and `ssh -V` | `openssh-client` installed with it (the dependency); port 22's banner `SSH-2.0-dropbear_...` before, `SSH-2.0-OpenSSH_10.6` after; uid 0; the forward refused (`administratively prohibited`, no banner through it); the file back byte for byte; an Ed25519 key; `OpenSSH_10.6`.; then the target's own `ssh` to its own sshd over loopback (status 0, the command's output) and `/usr/bin/scp` of 200000 bytes there and back (byte for byte), each in a 90 s timeout, so a session that does not end (NET-25, fixed) fails as 124. A bare `scp` is dropbear's (USR-12) |
| t | `pkg install ceessh`; `svc start ceesshd`; from the host a key login, an exit status, a login shell on a terminal, `ssh -W`, `scp` of 2000000 bytes there and back, an `sftp` batch; the target's own `ssh` over loopback; with `Subsystem rsync internal-rsync` added to its configuration, each `rsync` of the host (rsync, and macOS's openrsync) copies a tree there and back three times, with changes, `--delete` and `-z` between; with a key that `authorized_keys` limits to `internal-rsync -d /root/one`, a tree there and back, then `..` and a link out of the folder both ways, a command and `sftp`; then `pkg remove ceessh` and `svc start dropbear` | port 22's banner ceessh's, its host key the one step s made (the host's `known_hosts` still holds); the command's own status; the forward refused; the files back byte for byte; each tree back the same in names, links, modes, times and bytes, with nothing left for `rsync -n -c --delete` to do; the limited key's tree in its folder and back the same, all else refused, and the files outside unchanged; dropbear's banner again at the end |
| q | `pkg install sqlite`, first while a made-up record says that another package owns its program; a table with an index and a full-text table in write-ahead-log mode, 10000 rows in one transaction; a second process reads them | the first refused, with the owner's name; `wal`; every row, the index and the full-text table give what was written; `integrity_check` says `ok` |
| v | `pkg install valkey`; the service from `/usr/share/svc`; values, a counter and a Lua script by `valkey-cli`; `valkey-benchmark` with 20 clients; the service stopped and started | `PONG`; the server keeps no privilege; three rates named; the values still there |
| o | `pkg install openssl`; a key and a certificate made, verified and read; `s_client` against the harness | `OK`; `Verification: OK` with the system's bundle |
| y | `pkg install python`; `tests/pyport/check.py` from the harness over HTTPS | files, SQLite, programs, threads, processes, fifty `asyncio` clients and HTTPS each say ok; a certificate from another CA is refused; an ordinary user's start writes no compiled module |
| m | `pkg install make`; `tests/makeport/check.sh`'s part `package`, with zlib's source served by the harness | a project built with `-j4`, then only the file that changed, and a failing recipe's status; zlib built, and its own test; `/dev/null` still a device. make itself is built in `test-selfhost` (`docs/userland/testing.md`) |
| l | `pkg install perl`; `tests/perlport/check.pl` from the harness over HTTPS; `prove` | text and Unicode, files, processes and pipes, a server with twenty clients each say ok; a test file of two passes; perl's own record names the system's `cc` |
| e | `pkg install ceesafec`; `tests/ceesafeport/check.sh` with the C the compiler makes of itself and five of CosmoOS's sources, served by the harness | `work.cee` built with `cc`, dynamic and static: threads with a lock, a server and its clients as tasks, and an index past the end, which stops it (status 134); a value used after its move refused; the C of the five sources the same, by SHA-256, as this machine's ceesafec makes, which built the system; the compiler built by `cc` from its C, which makes the same of them, and a program that works |
| p | `pkg install ports`; `pkg keygen`; `pkg build` of `hello`, the fortunes, `libdemo` and, from its source archive, `zlib`; of a port whose build says who runs it; of three that fail | refused without a key; `hello` built, installed and run; `fortune` refused until `fortunes` is installed; `zlib` refused, its build not begun and nothing kept, while the archive's last byte is another, then built, its own test passed, and a program built with it; the build's user `pkgbuild`, its privileges none, the key unreadable and the key ring closed to it; no process of its left; the files root's with the recipe's modes; no package from a build or a test that fails or a file that is missing; refused by `pkg` while `build.pub` is not in the key ring |
| u | `pkg install tmux`; `tmux new` in an ssh session, `^B d`; `tmux attach` from a second connection | the status line; `[detached (from session work)]`; the window as it was; no session once its shell exits |
| z | a probe the target's `tcc` compiles calls `splice`, which the personality lacks; then the kernel's `unimplemented system call` lines | the probe's line (`pid N (unimpl)`) is there, so the check can see one; no line names a program the ports install (`PORT_PROGRAMS`); the base system's lines are listed in the result, not judged |

The first run (2026-11-19, x86-64) listed two calls of the base system's:
`cat 40` (`sendfile`) and `dropbear 322` (`execveat`), backlog LX-26 and
LX-27; on AArch64 the same two, `cat 71` and `dropbear 281`.

Each command of the ports boot has a budget of its own, 360 s
(`Boot.per_command`): `pkg install git`, 15 MiB fetched over HTTPS and
verified, took 146 s on x86-64 under TCG with the debug kernel.

## The interactive harness

`tests/boot/shelltest.py` types `pkg install hello && hello && pkg list`
and requires `hello, world (hello 1.1)` and a `list` line `hello 1.1
prints a greeting`. This runs in every build, release included, so
`pkg`'s verification path is exercised without the self-tests; `hello`
1.1 stays installed when the session ends.

## Results as of Phase 10

| Configuration | Result |
|---|---|
| debug, `-smp 4` | PASS: `SHTEST: PASS` with the package section, all `PKGTEST_MARKERS`, harness complete |
| debug, `QEMU_SMP=1` | PASS |
| release | PASS (interactive `pkg install hello` only) |
| `make host-test` | `test_pkg` ok |
| `make reproducible` | `reproducible: yes` including the repository files |

## Gaps

`test-pkg-net` does not cut a transfer to exercise the resumption on the
target (`make host-test-fetch` does, on the host), nor run with the clock
before an index's publication (`test_pkg` does). No fuzzing of the manifest, index or tar parsers (section 60's method
applies; the host test is the place). No test injects a write failure
during installation (PK4's rollback is reviewed, not exercised). No test
of several repositories in `repos.conf`, of `--reinstall`, of `search`,
or of `install FILE.cpk` with an unmet dependency. Timing of `pkg` is
not measured.

## `test-pkgtx`

Roadmap 1.2 B4's package transactions (PK11, PK12;
`tests/boot/pkgtx_test.py`, run by `make test-upgrade` and so by CI's
upgrade job on both architectures), on this build's installed system:

| Stage | Asserts |
|---|---|
| `tx-install` | `pkg install --stop-after=1 hello fortunes`, the machine killed once the first is on disk; the next boot's init rolls the root back to the transaction's snapshot and reboots once; then neither package is installed, `fsctl check` is clean, no `pkg-*` snapshot is left after the boot completes, and `pkg install` works (the lock went) |
| `tx-upgrade` | hello 1.0 and demolib 2.5, `pkg upgrade --stop-after=1` killed after the first of two: after the recovery both at their old versions; then a full upgrade takes both |
| `rollback` | `pkg rollback hello`: 1.1 back to 1.0, `pkg verify` clean, the two last versions kept |
| `space` | the root filled with `dd`: `pkg install fortune` refused, naming the KiB needed and free, nothing changed; installed once the room is back |

