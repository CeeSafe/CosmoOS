# Package system: design

## Formats

### Recipe (`ports/<dir>/port`)

Line-based, `key: value`, `#` comments, keys repeatable where noted.
Paths are relative to the port directory; nothing outside it is read.

```text
name: fortune                       # [a-z0-9][a-z0-9+._-]*, at most 63 bytes
version: 1.0                        # dotted numbers, optional -N revision: 1.0, 1.2.3, 1.0-2
summary: prints a line from the fortunes database
depends: fortunes >= 1.0            # repeatable; constraint optional: =, >=, <, <=, >
prefix: /usr                        # default /usr; where program: and file: destinations live
program: bin/fortune src/fortune.c  # repeatable: destination under prefix, then C sources; mode 0755
file: share/fortunes/fortunes.txt data/fortunes.txt 0644   # repeatable: destination, source, mode
```

A recipe with neither `program:` nor `file:` is an empty package (a
meta-package that only carries dependencies). The directory name is
free; two directories may carry the same `name` with different versions
(the tests use `hello` 1.0 and 1.1).

### Package (`<name>-<version>.cpk`)

A ustar archive exactly as `scripts/mkbootarchive.py` writes them (mode
field honoured, uid/gid 0, mtime 0, no prefix field, regular files only,
names at most 100 bytes), followed by the 88-byte `COSMOSIG` trailer of
`kernel/include/kernel/modsig.h` (`sig[64] key_id[8] version=1 algo=1
magic="COSMOSIG"`), whose signature covers every byte before it.

The first entry is `+MANIFEST`; the rest are the files, paths relative
to `/` without a leading slash (`usr/bin/fortune`), sorted by path:

```text
name: fortune
version: 1.0
summary: prints a line from the fortunes database
depends: fortunes >= 1.0
file: usr/bin/fortune 0755 18432 <128 hex chars of SHA-512>
file: usr/share/doc/fortune/README 0644 220 <sha512>
```

Every `file:` line names a member that must follow, in that order; a
member not in the manifest, a manifest line without a member, a size or
checksum mismatch, a path with `..`, an absolute path, or a path that is
not under a directory `pkg` may write to (anything is allowed except
`/boot`, `/dev`, `/tmp`, `/mnt`) makes the package invalid.

**The signed list.** After the tar's two zero blocks stand 88 bytes more, a second `COSMOSIG` trailer, whose signature
covers the text of `+MANIFEST` alone; the package's own trailer comes behind and covers them too. So the manifest
is a list that the kernel can check by itself, without the package, where only signed programs run
(`docs/kernel/security/design.md`, "Signed programs"). `pkg` from before them reads to the zero blocks and does not see it, and a
package without one installs as ever.

### Repository `INDEX`

Stanzas separated by one blank line, sorted by name then version, with
the same trailer appended:

```text
name: fortune
version: 1.0
summary: prints a line from the fortunes database
depends: fortunes >= 1.0
file: fortune-1.0.cpk
size: 20480
sha512: <128 hex>
```

`size` and `sha512` describe the package file including its trailer.

A network repository's index starts with a header stanza (PK10), which
`tools/pkgbuild.py publish` adds to a built index before signing it again:

```text
serial: 42
published: 2026-10-18T12:00:00Z
expires: 2026-11-17T12:00:00Z
```

`serial` is a positive integer that increases with every publication;
the times are UTC, `expires` at most 90 days after `published`
(`PKG_INDEX_MAX_DAYS`). The
build's own index (`make ports`, the one in the boot archive and on an
installed system's disk) has no header, so it stays a pure function of
the tree and the key.

### The metadata database (`/var/db/pkg/`)

```text
/var/lib/pkg/repos/<repo>/INDEX         each repository's last accepted INDEX (trailer stripped)
/var/cache/pkg/<repo>/<file>            a package being fetched (<file>.part until whole), removed after use
/var/db/pkg/installed/<name>/MANIFEST   the package's manifest as installed, plus "dir: /path" lines for
                                        the directories this package created (deepest last)
/var/db/pkg/lock                        present while a mutating pkg runs
```

One file per package, staged as `MANIFEST.new` and committed by a single
`rename`, so a crash or a failure leaves either the old record or the
new one, never a mixture (`dir:` is a record-only key; the builder never
emits it and a package carrying it is not rejected but its directories
are ignored).

### Configuration

```text
/etc/pkg/repos.conf     one repository per line: NAME URL [pin sha256:HEX] [insecure]
/etc/pkg/keys/*.pub     accepted Ed25519 public keys, 64 hex characters (tools/keys/*.pub format)
/etc/ssl/certs/ca-certificates.crt   the certificate authorities a network repository's server must chain to
```

`URL` is `file:///DIR` (a directory: the live image's `/boot/repo`, the
installed system's `/var/lib/pkg/repo`), `https://...`, or `http://...`
with `insecure` (refused otherwise). `pin sha256:HEX`, for an https
repository, also requires the SHA-256 of the server key's DER
SubjectPublicKeyInfo to be `HEX`. A line that is a directory alone, the
form before P6, is a `file://` repository named `local` (then `local2`,
...), so a `repos.conf` an operator kept still works. `#` starts a comment.

## Network repositories (roadmap 1.1 P6)

A network repository is a directory served over HTTPS: `INDEX` (with its
header) and the `.cpk` files it names. `pkg` fetches through
`/bin/cosmo-fetch` (`ports/mbedtls/README.md`), which `userland/lib/fetch.c`
runs: the native libc `pkg` is built on has neither a resolver nor TLS, so
the transfer is that program's and every check of what arrives is `pkg`'s.

- **The server.** `cosmo-fetch` checks the certificate as `wget`'s
  `ssl_client` does (`tls_common.c`): the chain to the bundle, validity at
  the wall clock's time, the URL's host, and the pin when `repos.conf`
  gives one. All of it in the handshake: a refused server receives no
  request, so no `INDEX` is read from it. Redirects are followed only to
  the same scheme, host and port.
- **`pkg update`**, for each repository in order: `INDEX` is fetched to
  `/var/lib/pkg/repos/<repo>/INDEX.new` (at most 4 MiB), its signature
  verified against the ring, then its header alone read and checked
  against the clock and against the serial accepted last from that
  repository (PK10), before any package line is parsed; then it is parsed
  and stored. A refusal leaves the stored index as it was. Every
  repository is tried: a refusal is exit 3, any other failure 1, except
  that a repository not reached (no network, an HTTP error) is only
  reported when another was updated, so an offline installed system's
  `pkg update && pkg install` works from its disk.
- **`pkg install` and `upgrade`** resolve over the stored indexes, merged
  in `repos.conf`'s order, each entry remembering its repository. A
  package from a network repository is fetched into
  `/var/cache/pkg/<repo>/<file>.part` (resuming one a cut transfer left,
  at most the index's size), renamed, and checked by the same
  `load_package` as before (size and SHA-512 against the index, then the
  signature, manifest and members), so nothing fetched is installed
  unverified. A copy that does not match after a resumed transfer is
  fetched once more from the start; then the file is removed whatever the
  outcome.
- **A `file://` repository** is read in place, as before, without the
  freshness rule: it is the system's own disk, which whoever can write it
  could fill with a key of their own, and `cosmo-upgrade --rollback`
  returns an older one on purpose.

**Freshness (PK10).** A signature says who made an index, not when, so
an attacker between the system and the server (or a stale mirror) could
serve an old signed index, holding back a security update. The header
closes that: an index older (by serial) than the last one accepted is
refused, and so is one past its expiry, which bounds how long a
withheld update can go unnoticed to 90 days. The publisher re-signs the
index weekly with a new serial and expiry even when nothing changed; the
bound is what a lapse of that schedule costs (GitHub disables a schedule
after 60 days without repository activity, so 30 days, the bound before
v1.0.7, could expire every system's index while nobody watched).

A network repository therefore holds two signings of one index, with one
serial: `INDEX.90`, valid for 90 days, which `pkg` fetches first, and
`INDEX`, valid for 30, which `pkg` before v1.0.7 reads (it refuses a
longer validity) and which `pkg` reads after an HTTP error for
`INDEX.90` (a publisher before v1.0.7). Both are checked alike, so the
fallback gives a server nothing it could not have by serving the 30-day
signing as `INDEX.90`. An expired index is refused with one sentence:
`pkg: NAME: the index (serial S) expired at T, so the repository must be
signed again by its publisher before pkg update accepts it; the stored
index is unchanged`, and `update` exits 3. The
check is only as good as the clock: a clock before the index's
publication (an RTC never set) is refused with a message saying to set
the clock, rather than accepted as "not yet expired".


## The builder (`tools/pkgbuild.py`)

```text
pkgbuild.py build --port DIR --out REPO --cc CC --cflags "..." --ld LD --ldflags "..." --ldscript user.ld
                  --crt0 crt0.o --libc libc.a --sign-key KEY [--test-fixtures]
pkgbuild.py index --repo REPO --sign-key KEY
```

`build` parses the recipe, compiles each `program:` (one `clang -c` per
source into a scratch directory under `REPO/.build/<name>-<version>/`,
one `ld.lld` with the same flags `userland.mk` uses; the build fails on
any warning because the flags carry `-Werror`), computes each file's
SHA-512, writes the manifest, assembles the archive (sorted, mtime 0),
and signs it by calling `scripts/modsign.py sign`. The output is
byte-identical across runs and hosts (`make reproducible` checks it):
the only inputs are the recipe, its sources, the toolchain flags and the
key. `--test-fixtures` additionally writes `badsig-1.0.cpk` (a copy of
`hello-1.0.cpk` with one payload byte flipped after signing: the
signature no longer matches) and `badsum-1.0.cpk` (a valid signed
package whose `INDEX` stanza carries a wrong `sha512`); their stanzas are
added by `index` when the files exist.

`index` lists `*.cpk` in the repository, reads each manifest, writes
`INDEX` sorted, and signs it. `make ports` runs `build` for every
directory under `ports/` and then `index`; the Makefile adds every file
in the repository to the boot archive as `repo/<file>`.

## Cross-built ports (roadmap 1.3 R3)

R3 packages the software a server needs: OpenSSH (`ssh`, `scp`, `sftp`,
`ssh-keygen`, and `sshd`), curl, git and nano. Each is built on the host
from a pinned upstream release, the way BusyBox and dropbear are, and
installed with `pkg install` from the network repository. None of them is
built on the target. That was roadmap 1.2's A track, and it is not 1.3's.

**The build.** Each port is a `ports/<name>/<name>.mk` recipe. It
fetches the source through `scripts/fetch-pinned.py` (the version and
SHA-256 are in the port's README) and configures it for
`<arch>-linux-musl` with BusyBox's `cc` wrapper. Every program is linked
statically against the musl sysroot and compiler-rt builtins the BusyBox
port builds, with `-ffile-prefix-map` set. A package therefore requires no
shared library and depends on nothing the base system might upgrade under
it. The libraries a port needs are built the same way and linked in. They
are not packages of their own:

| Port | Package(s) | Linked in |
|---|---|---|
| zlib | none (a library) | |
| ncurses | none (a library); `xterm-256color`, `tmux-256color`, `vt100` and `linux` compiled in as fallbacks, so there is no terminfo tree | |
| nano | `nano` | ncurses |
| curl | `curl` | mbedTLS (`ports/mbedtls/`), zlib |
| git | `git` (`git`, and `git-remote-https` under `/usr/libexec/git-core`) | curl's library, mbedTLS, zlib |
| OpenSSH | `openssh-client` (`ssh`, `scp`, `sftp`, `ssh-keygen`); `openssh-server` (`sshd` and its helpers) | its own crypto (`--without-openssl`), zlib |
| libevent | none (a library) | |
| tmux | `tmux` | libevent, ncurses |
| SQLite | `sqlite` (`sqlite3`) | nothing |
| Valkey | `valkey` (`valkey-server`, `valkey-cli`, `valkey-benchmark`, a service definition) | the libraries its source carries, Lua among them |
| OpenSSL | `openssl` (the command and its configuration) | nothing |
| CPython | `python` (`python3` and the standard library, compiled ahead of time) | zlib, OpenSSL, SQLite, ncurses |
| Perl | `perl` (its scripts and the standard library) | nothing |
| GNU make | `make` | nothing |
| CeeSafe | `ceesafec` (the compiler, and a header its runtime wants) | nothing |
| ceessh | `ceessh` (`ceesshd`, with its SFTP server and key generator) | nothing: its cryptography is CeeSafe's |

TLS is mbedTLS, as it is for `wget` and `cosmo-fetch`. It checks against
the same bundle, `/etc/ssl/certs/ca-certificates.crt`, so a port has no
trust store of its own. OpenSSH is built without OpenSSL. Its own code
provides Ed25519, ChaCha20-Poly1305, AES-CTR and GCM, and the
Curve25519 and ML-KEM key exchanges. RSA and ECDSA keys are not
available.

**The package.** A recipe stages its install into a directory beside
`$(OUT)` (`make DESTDIR=...`). `ports/<name>/package` then names what the
package takes from that stage:

```text
name: curl
version: 8.17.0
summary: transfers data from or to a server (HTTPS by mbedTLS)
depends: openssh-client             # repeatable, as in a recipe
file: usr/bin/curl 0755             # repeatable: a path in the stage and its mode
file: usr/share/man/man1/curl.1 0644
```

`pkgbuild.py pack --package FILE --root STAGE` makes the `.cpk` from it.
This is the same archive `build` writes, with the same manifest,
signature and byte-for-byte reproducibility. Nothing is read through a
symbolic link, whether in a path's last component or in any directory
on the way, so a link in a stage cannot put a file from outside it into
a signed package. The file is named `package`
rather than `port` so that `make ports`, which globs `ports/*/port`,
does not pick it up. `pack`'s command-line form, which `busybox-dyn` and
`cosmo-upgrade` use, stays as it is.

**The ports repository.** `make server-ports` builds every
`ports/*/package` into `$(OUT)/pkg/server/` and indexes it there, signed
with the package key. It is not added to the boot archive, which the
loader reads into memory on every boot. The release set gains
`cosmoos-ARCH-ports.tar`, that directory as a tar. Two builds must make
it byte for byte the same, as they must the rest of the set.
`scripts/publish-repo.py` copies its `.cpk` files into `repo/ARCH` beside
the boot archive's and indexes them together. An installed system's
`repos.conf` already names that directory, so neither `pkg` nor the
installer changes. The live system's repository is still `/boot/repo`
only, so these packages are installed on an installed system.

**sshd in place of dropbear.** dropbear stays the base system's ssh
server. `openssh-server` ships `/etc/svc/sshd` and its start script,
`/etc/ssh/start`. The script makes the Ed25519 host key at its first
run, as dropbear's does, then runs `svc stop dropbear` and execs
`sshd -D -e` on port 22, with the privilege separation user `sshd` and
`/var/empty`. The service file says `after dropbear`, so at boot dropbear
starts and sshd then takes its place. After `pkg install openssh-server`,
`svc start sshd` makes the switch without a reboot; `pkg` runs no
scripts, so it does not do this itself. `pkg remove openssh-server`
removes `/etc/svc/sshd` with the package, and dropbear serves again after
the next boot, or after `svc stop sshd` and `svc start dropbear`: removing
the package does not stop a running sshd, which keeps port 22. Neither `pkg` nor `svc` gains a
key for this. `sshd_config` is the package's, written for this system:
public-key logins only, root by key (as dropbear allows), and the `sftp`
subsystem `sftp-server` from the base system.

**ceesshd in place of dropbear.** The `ceessh` package holds an ssh
server written in CeeSafe (`ports/ceessh/README.md`), built from the C
its `ceesafec` generates. It takes port 22 as `openssh-server` does:
`svc start ceesshd` stops dropbear and `sshd`. It has had no outside
review, so dropbear stays the base system's server.

**What the Linux personality lacks.** Anything a port needs that CosmoOS
lacks is found by running it. `lx_unknown` logs the first eight
unimplemented calls of each process, and `make test-ports` fails on
those lines. Each call added is listed in R3's report with its PR. Known
before any build: curl and OpenSSH both set `TCP_NODELAY` and
`SO_KEEPALIVE`, which `setsockopt` takes since NT1's options (backlog
LX-8 lists what it still refuses). New kernel
code is CeeSafe (roadmap 1.3).

**The acceptance test (`make test-ports`).**
`tests/boot/ports_test.py` builds on `pkgnet_test.py`. It installs the
system, boots the installed disk, and serves the ports repository
together with the boot archive's over HTTPS from the host, with the test
certificate authority, as `pkgnet_test.py` does. It then runs, on both
architectures:
- `pkg install nano curl git openssh-client openssh-server`;
- `nano` editing a file under the harness's terminal (`ssh -tt` over a
  host pty, `net_login_test.py`'s `ssh_pty_session`);
- `curl` fetching over HTTPS from the host's server, and a certificate
  it must refuse;
- `git clone` over HTTPS from the host, and a commit in the clone;
- `svc start sshd`, a key login to sshd (its version string, not
  dropbear's), and `scp` both ways.

## Built on the system (roadmap 1.2 A3)

`pkg build NAME` makes a package on CosmoOS from a port's recipe, with the
system's own compiler, and signs it with a key of this system's.

```text
pkg keygen                       # once: /etc/pkg/build.key and /etc/pkg/keys/build.pub
pkg install ports                # the recipes, under /usr/share/ports
pkg build [--no-test] NAME|DIR   # the package: /var/lib/pkg/built/NAME-VERSION.cpk
```

**The recipe** is the format above with these keys more, which
`tools/pkgbuild.py` does not take:

```text
source: https://zlib.net/zlib-1.4.tar.gz 02dd...   # repeatable: address, SHA-256
patch: fix.diff                                    # repeatable: applied with -p1, in this order
needs: make                                        # repeatable: like depends, but only for the build
build: build.sh                                    # a script of the port's: sh -e, in the sources' directory
test: test.sh                                      # one more, after it and every program:; not with --no-test
staged: lib/libz.a 0644                            # repeatable: a file under the prefix that the build installed in
staged: include/ 0644                              #   $STAGE, or every regular file of a directory
```

The scripts are given `STAGE` (where to install to), `PREFIX` (the recipe's),
`PORT` (the port's directory, with the archives beside its files) and `CC`,
and a home and a temporary directory of their own; nothing else of the
caller's environment. An archive that holds one directory is entered. A
`program:` is compiled by `cc -O2`.

**The order.** Nothing of the port's runs before what it names was looked at:
the recipe's own lines, the installed packages that `depends:` and `needs:`
ask for, then every source, fetched by `cosmo-fetch` and compared with its
SHA-256 before it is unpacked. A source is kept under
`/var/lib/pkg/sources/SHA256`, so a second build fetches nothing; one that
differs is not kept.

**The build user.** Archives are unpacked, patches applied, scripts run and
programs compiled by the user `pkgbuild`, which the first build makes, with no
privilege (`priv -d all`), in `/var/lib/pkg/build`, which is gone afterwards.
It can read what any user can. It cannot read the key, write outside its
directory, or open a raw socket; it can use the network, and it shares the
machine's process list. The next build is not run while one is under way.

**From the stage to the package.** The files a package takes are named in the
recipe, never found by looking. When the port's commands are done, every
process of the build user is killed, so that nothing changes any more; then
`tar`, still as that user, reads the named files, and root unpacks them into a
directory of its own. A link that the build left in its stage therefore shows
only what the build user could read. `/usr/lib/pkg/pkgpack`
(`userland/system/pkgpack.cee`) packs from there: it refuses what is no
regular file and every path that a package may not have, takes libraries'
names from the ELF files as `pkgbuild.py` does, and writes the same bytes as
`pkgbuild.py pack` for the same files and key (`tests/host/test_pkgpack.py`).

**The key.** `pkg keygen` makes an Ed25519 key, readable by root alone, and
puts its public half where `pkg` looks for the keys it trusts. The system's
own packages are therefore installed like any other, and another system
refuses them until its operator copies `build.pub`. Whoever is root can sign:
the key says that a package was made here, not that it is good. The kernel
knows only the keys it was built with, so where only signed programs run,
those of such a package do not.

It is two programs beside `pkg`: `/usr/lib/pkg/build`, a script
(`pkg/build.sh`), which `pkg build` and `pkg keygen` run (`pkg/build.cee`), and
`pkgpack`. A package's bytes are not promised to be the same on another
system: a build sees this one's compiler, clock and packages.

## `pkg` on the target (`pkg/`)

```text
pkg/
  pkg.h        limits, exit statuses, paths, the structures and the C interfaces below
  pkg.c        main, the commands, the database (/var/db/pkg records, lock) and the file helpers
               (read whole file, write through rename, mkdir -p with a record, remove empty directories)
  pkgparse.cee the decoders, in CeeSafe (roadmap 2.0 SA5; C interface pkgparse.h): manifest and index
               stanzas (key: value lines), versions and their comparison, dependency constraints, names,
               sonames, path confinement, hex, times, and the ustar header
  manifest.c   the manifest and index around the decoders: allocation, the messages, formatting, repos.conf
  tar.c        ustar reader over an in-memory buffer: iterate (name, mode, size, data) through the decoder
  ceesafe_panic.c  CeeSafe's panic hook in pkg: print the reason and the source line, abort
  verify.c/.h  COSMOSIG trailer: split, key ring lookup (/etc/pkg/keys), ed25519_verify; sha512 helper
  pkg.mk       builds /sbin/pkg from these plus kernel/security/{sha512,ed25519}.c; the ports target
```

The database and file helpers were planned as `db.c` and `fs.c`; they
are small enough that they live at the top of `pkg.c`.

### Reading a package

```text
load_package(path):
  blob = read whole file (limit 64 MiB)
  payload, trailer = split_trailer(blob)          (magic, version 1, algo 1)
  key = ring_lookup(trailer.key_id)               -> "unknown signing key" when absent
  ed25519_verify(trailer.sig, payload, key)       -> "bad signature"
  members = tar_next(payload)                     (bounds, checksum of each header, ustar magic, regular files,
                                                   names of at most 100 bytes; a buffer ending on a member
                                                   boundary is the end even without the two zero blocks)
  first member is "+MANIFEST" -> manifest_parse (a malformed "key: value" line is an error); else refused
  walk manifest file: lines and members in lockstep: name, size, mode, sha512 must agree; an extra member
  or a missing one is refused
```

Only after every check passes is anything written. The index checksum
(`sha512:` of the whole `.cpk`) is checked before the signature when the
package came from a repository, so a corrupted download is reported as
such rather than as a bad signature.

### Version and constraints (`pkgparse.cee`)

`1.2.3-4`: dotted numeric components compared left to right (missing
components are 0), then the revision. Constraint grammar: `name`,
`name OP version` with `OP` in `= >= <= < >`; spaces optional. The
newest index version satisfying all constraints imposed by the request
and by every dependant in the closure is chosen; an installed version
that violates a constraint is replaced by the newest satisfying index
version (`pkg: NAME will be upgraded from A to B`, or `downgraded` when B
is older), and the install fails
when the index has none.

### Resolution (`pkg install`)

Every constraint seen on a name is remembered in a constraint set
(`cons_add`), seeded with the `depends:` of every installed package so
that an upgrade never breaks an installed dependant. A package is
chosen as the newest index version satisfying all constraints on its
name (`index_best_all`). The result does not depend on traversal order:

```text
plan_build(requests):
    add every installed package's constraints
    repeat up to 16 times:
        plan = []; retry = false
        for req in requests: resolve(req)
        if not retry: return plan
    fail "cannot settle versions"
resolve(d):
    add d to the constraints on d.name
    if d.name is planned: if the planned version violates the constraints now known: retry = true; return
    cycle through d.name -> error
    if installed (and not --reinstall) and the installed version satisfies all constraints: return
        (installed but violating: the newest satisfying index version is planned: "will be upgraded", or "downgraded")
    chosen = index_best_all(d.name); none -> error listing the constraints
    mark visiting; for dep in chosen.depends: resolve(dep); unmark
    plan.append(chosen)                             (dependencies first)
```

At most 16 distinct constraints are kept per name; a 17th fails the
resolution outright rather than being ignored. A later constraint that
invalidates an earlier choice triggers a rebuild
with the enlarged constraint set (`demo-a` wants `demolib >= 2`, `demo-b`
wants `demolib < 3`: 2.5 is chosen in either order). Constraints
gathered from a candidate that a later round discards stay in the set
for that run: a slightly over-constrained plan can fail where a search
would succeed (recorded).

Then, in order: open the package file (`<repo>/<file>`), check size and
SHA-512 against the index stanza, `load_package`, install.
`pkg install NAME=VERSION` turns the argument into the constraint
`NAME = VERSION`; an argument containing `/` is a package file, whose
dependencies are resolved from the index when they are not installed.
With `-n` each step prints what it would do (`pkg: installing ...`) and
writes nothing.

### Installing one package

```text
install(pkg):
  stage the record: write installed/<name>/MANIFEST.new (a database that cannot be written stops here)
  phase 1: for each file: mkdir -p its directory (recording every directory that did not exist),
                          write "<path>.pkgtmp" with the manifest mode   (nothing visible changes)
  phase 2: restage MANIFEST.new with "dir:" lines (directories created plus the previous version's),
           commit: rename MANIFEST.new -> MANIFEST (one rename, one file)
  on any failure in phases 1 or 2: unlink the temporaries, remove the directories created, delete
           the staged record: the old record and the old files stand exactly as they were
  the signed list, or that there is none: to /var/lib/programs/<name>, and to the kernel (/dev/programs)
  phase 3: rename every "<path>.pkgtmp" into place (a rename that fails is reported; verify shows it)
  if a previous version was installed: unlink files of the old manifest that the new one lacks
           (one that cannot be removed is appended to the record so it stays owned), remove its
           recorded directories that are empty
```

Nothing visible changes before the record is committed, and the record
is committed before any file of the previous version is touched or
replaced, so the database describes files that exist at every step. The
only window left is phase 3 itself: a rename that fails (in practice
only when the filesystem is out of memory) leaves that path with the old
content under the new record, which `verify` reports and a reinstall
repairs.

A file that already exists and belongs to another installed package is
a conflict, reported before writing (`pkg` scans the installed manifests
for each path).

Where only signed programs run, a package that brings no list, or one that the kernel refuses, is
installed all the same, and `pkg` says that its programs will not run here.

### Removing

`pkg remove NAME`: refuse when another installed package `depends:` on
it (list them; `-f` overrides); unlink every manifest file (a file
already missing is fine); if any file could not be removed, the record
is rewritten to list only the files still on disk (so the database keeps
describing the filesystem, the files stay owned, and a later `remove`
finishes the job) and the command fails; if that record cannot be
written either, the record is dropped and the stuck files are named as
untracked, so the database never lists files that are gone; if even the
drop fails the command says the database is unwritable and that the
record is stale until `pkg remove` is repeated; otherwise
`rmdir` the recorded directories deepest first (non-empty ones are left)
and remove the record, and the signed list with it (what is running goes on; the kernel forgets the files
at its next start).

### Shared libraries (roadmap 1.1 P4)

Minimal dependency checking, no solver. The builder writes `provides:`
for each shared library a package installs (its `DT_SONAME`) and
`requires:` for each `DT_NEEDED` of its ELF files that it does not
provide (`pkgbuild.py`'s `elf_libs`), plus a recipe's own lines.
`pkg install` (every path, through `install_loaded`) refuses a package
whose `requires` names a library that neither the base system
(`/etc/pkg/provides`: `libc.so`, musl's, at `/lib`), nor the package
itself, nor an installed package provides: `pkg: NAME requires the
library SO, which neither the base system nor an installed package
provides; install the package that provides it first`. Resolution does
not follow `requires` (a package that needs a library package says so
with `depends:` as well). `pkg remove` refuses a package that provides a
library another installed package requires and nothing else provides:
`pkg: NAME: OTHER requires its library SO` (`-f` overrides, as for
`depends`), and an install that replaces a package with a version that
no longer provides such a library is refused the same way: `pkg: NAME:
OTHER requires its library SO, which NAME-VERSION does not provide`
(`libs_still_required`, before anything is written). The checks read
one view of the installed packages' libraries, loaded from the records
once per command and kept current by the command's own installs and
removals, `-n` included: `pkg install -n libdemo demo-c` passes as the
real one does. With more than 128 installed (`PKG_LIB_SCAN`) the view is
incomplete and the checks refuse rather than miss one (`-f` goes on). The builder refuses a
name `pkg` would not parse (name characters with `.so` in them, at most
63 bytes) and more than 32 of either kind. The repository's `busybox-dyn` (`/usr/bin/busybox-dyn`,
BusyBox linked against `libc.so`) requires `libc.so` only.

### Upgrade

For every installed package whose index has a newer version satisfying
the constraints of the other installed packages: install it (the
"previous version" path above). `pkg upgrade NAME...` restricts the set.

### Transactions (roadmap 1.2 B4, PKG-3)

`install`, `remove`, `upgrade` and `rollback` are each one transaction
over the root filesystem. Each plans its whole change first -- the files
named, and every package the index adds for them -- and then, before the
first change, takes a cosmofs snapshot of the root, `pkg-tx-<seconds>`
(`tx_begin`, through `userland/lib/rootsnap.c` and `/dev/fsctl`), and
records its name in `/var/db/pkg/tx-active`, synced (the snapshot does not
hold the record). When the command ends, done or failed, it syncs,
deletes the snapshot, then the record (`tx_end`). So a record naming a
snapshot still there is exactly a transaction cut short: an operator
cannot name a snapshot `pkg-*` (`cosmo-snap` refuses the prefix), and a
snapshot a finished command failed to delete has no record naming it.

- **Interrupted** -- killed, the power cut: the snapshot and its record
  are left on the root. At the next boot init finds them before any
  service starts (`pkg_recover`), asks for a rollback to the snapshot at
  the next mount -- B1's pending-rollback record, the tree it replaces
  kept as `pkg-undone-<seconds>` -- and reboots once. That boot's mount
  makes the snapshot the live tree (which has no record: it is older than
  it); init sees the snapshot's `LIVE` flag, while the rollback's hold
  lasts, deletes it, notes the `pkg-undone-*` it made, and boots on; when
  the boot completes the hold goes and init deletes that one. Any other
  `pkg-tx-*` is said and left. Every boot removes `pkg`'s lock, which no
  `pkg` outlives. A request for several packages is so
  all or nothing across an interruption. A rollback the mount did not
  apply (the record refused, no room; backlog CFS-20) is the loop guard:
  init says so and boots on instead of rebooting again.
- **Failed** -- a refusal, an error writing: not undone. What completed
  stays, as it did before transactions, and the snapshot goes. Rolling the
  whole root back on an error would undo whatever else had changed on it.
- **Room**: before the snapshot, the root's free space (SNAP_LIST's pool
  record) must hold twice what the plan's packages take -- they are
  written beside the old files, and kept for `pkg rollback` -- plus 512
  KiB for the snapshot's own blocks; else `not enough space for this
  install: about N KiB needed ..., M KiB free; nothing changed`, and
  nothing is. A removal on a root that lacks that room runs without a
  transaction, saying so: it gives the room back. A plan with nothing to
  do takes none.
- **No snapshots**: a root that keeps none (the live image's ramfs, a
  pool older than format 11, a kernel older than snapshots) has no
  transactions, and `pkg` says so. Snapshots that exist but cannot be
  reached refuse the command, with nothing changed.
- **Format 12**: the first snapshot taken on a format-11 root raises it
  to 12 (B1, "Format version 12"), which a release reading 11 at most
  (v1.0.7 and older) cannot mount. A transaction must not take away the
  way back to such a release, so on a format-11 root `pkg` takes one only
  when every boot set kept on the ESP reads 12:
  `/var/lib/cosmo-upgrade/oldest-format`, which `cosmo-install` writes as
  `none` (a fresh install keeps no other set) and `cosmo-upgrade` rewrites
  after each switch (the least of what the current set's and
  `\cosmo\prev`'s kernels read). Without it -- a root upgraded by v1.0.7
  or older -- or naming 11, `pkg` says `no transaction: its snapshot would
  raise / to format 12, which a release kept for cosmo-upgrade --rollback
  cannot mount` and runs as it did before transactions.
- `--stop-after=N` stops a transaction once N packages are in place,
  synced, and waits to be killed: the harness's exact interruption
  (`test-pkgtx`).

Snapshots named `pkg-*` are the program's: `cosmo-snap list` leaves them
out unless given `--all`.

### Rollback (`pkg rollback NAME`)

Every package installed is kept, its signed file as fetched, in
`/var/cache/pkg/kept/NAME/`, written before the package is installed (a
copy that cannot be written refuses the install), with `ORDER` naming
the version installed and the one it replaced, no more (`kept_stage`,
`kept_commit`). A replaced version installed before `pkg` kept copies is
named without a file. `pkg rollback NAME` loads the one before -- its
kept copy, signature checked again, or else that version from the
repositories, checked against the index as an install's -- refuses it if
it would leave an installed dependant's constraint unmet or needs a
package not installed at a version it accepts (`-f` overrides), and
installs it as an upgrade would, in a transaction of its own: its files
back, the newer version's extra files removed. Rolling back again returns
to the newer one.

### Verify

Recompute SHA-512 of every installed file against the recorded manifest;
report missing and modified files; exit 1 if any.

## Ownership, memory, limits

`pkg` is a short-lived program: it reads whole files into `malloc`
memory (a package at most 64 MiB, an index at most 4 MiB), keeps parsed
stanzas in arrays (at most 1024 index entries, 64 dependencies per
package, 4096 files per package, 256 recorded directories), and frees
what it can as it goes. Every limit is a constant in `pkg.h` and a clear
error message. The installed packages' names are read whole into a heap
array (`installed_all`), as many as there are: the walks over the
database once read 128 and passed over the rest silently (PKG-1). Out of
memory there, the command stops rather than walk part of the database.

## Concurrency

None: one `pkg` at a time is assumed. A lock file (`/var/db/pkg/lock`
created with `O_EXCL`) refuses a second concurrent run. A transaction cut
short leaves it; init's recovery removes it with the transaction
("Transactions"). Without a transaction (a root that keeps no snapshots)
a stale lock after a crash is removed by hand (`pkg` says so). Records are written
through `rename`, so the database is never half-written.

## Error handling

Every failure is a message on stderr in the form `pkg: <what>: <why>`
and exit status 1 (`EXIT_FAILED`; 2 `EXIT_USAGE` for usage errors, 3
`EXIT_REFUSED` for a verification failure: `not signed`, `bad signature
(key X.pub)`, `unknown signing key ID`, `checksum does not match the
index (corrupt or replaced)`, a malformed package or manifest, so
scripts can tell "refused" from "failed"). Nothing is written before a
package passed every check; a failure while writing rolls the package
back.

## Security

The boundary is the package file and the index: both are parsed with
bounds on every field, sizes are checked against the archive, checksums
against the index, signatures against the key ring, and paths are
confined (no `..`, no absolute paths, nothing under `/boot`, `/dev`,
`/tmp`, `/mnt`). Changing what is installed (`install`, `upgrade`,
`remove`, unless `-n`) needs the `sys_admin` privilege (roadmap M5),
which `pkg` reads from `/proc/self/status`; `update` and the queries do
not. The key ring directory is trusted content of the root filesystem.
`pkg keygen` adds this system's own key to it; what a port's build may do
is above ("Built on the system").
A network repository's server is authenticated by its certificate and its
index by the signature; replay and withholding are bounded by the index's
serial and expiry (PK10).

## Reproducibility

Packages and the index are deterministic functions of the tree and the
key: sorted members, zero timestamps, fixed ownership, the same compiler
flags as the userland (`-ffile-prefix-map`), and a signature that is
deterministic for Ed25519. `scripts/check-reproducible.sh` compares
every `pkg/repo/*` file across two builds.

## Future extensibility

- Rollback: keep the previous version's package file in
  `/var/cache/pkg` and the previous manifest; `pkg rollback NAME`.
- More ports in the tree that the system builds itself, and a build that
  cannot see the system's processes or its network (namespaces).
- Key rotation
  (several keys in the ring already work; revocation lists do not
  exist), delta packages.
