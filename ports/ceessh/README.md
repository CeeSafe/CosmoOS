# ports/ceessh

`ceesshd`, an ssh server written in CeeSafe (https://github.com/CeeSafe/ceessh), as the `ceessh` package. The base
system's ssh server stays dropbear (`ports/dropbear/`), and OpenSSH's `sshd` stays a package (`ports/openssh/`):
**ceessh has had no outside review, so nothing installs it by default.**

| Source | Version | SHA-256 |
|---|---|---|
| ceessh, as generated C (`ceessh-0.1.10.tar.gz`, its `tools/dist.sh`) | 0.1.10 | `CEESSH_SHA256` in `ceessh.mk` |

## The build (`ceessh.mk`)

The archive holds the C that `ceesafec` generates from ceessh, `ceetls` (its cryptography) and CeeSafe's library. It is
generated C and not CeeSafe because ceessh needs ceesafec 0.95.124 or later, and the kernel's pinned one
(`scripts/cee-gen.py`) was older when the port was made. It no longer is; the port still takes the C. The same sources and `ceesafec` give
the same archive.
It is fetched from `dist/` in ceessh's
repository, by commit, then from this repository's
[`pinned-sources`](https://github.com/CeeSafe/CosmoOS/releases/tag/pinned-sources) release.

It is built as dropbear is: static, against the BusyBox port's musl sysroot and compiler-rt builtins, through its `cc`
wrapper. It links nothing else. `-ffile-prefix-map` keeps the build directory out of the binary.

## The package

- `/usr/sbin/ceesshd`: the server, its SFTP server, and its key generator (`ceesshd -K`);
- `/etc/ssh/ceesshd_config`: what the `openssh-server` package's `sshd_config` allows, in the same words;
- `/etc/svc/ceesshd` and its start script `/etc/ssh/ceesshd-start`, which makes the Ed25519 host key if there is none.

The host key is `/etc/ssh/ssh_host_ed25519_key`, the `openssh-server` package's, in OpenSSH's format, so a client that
knows this system by that key goes on knowing it. dropbear keeps a key of its own.

**Switching.** After `pkg install ceessh`, run `svc start ceesshd`: it stops dropbear and `sshd` and takes port 22. At
boot it starts after dropbear. If `openssh-server` is installed too, both services start at boot and the last one has
the port, so install one of the two. To go back, run `svc stop ceesshd`, `pkg remove ceessh` and `svc start dropbear`.

**Rights.** The service keeps the supervisor's privileges, as `sshd`'s does. Each connection has a monitor with them,
a process that reads what the client sends, and, after the login, one that is the user's. The second gives its rights
up first: it is user and group 65534 (or `sshd` or `nobody`, if there is one), shut in `/var/empty` or `/run/ceesshd`.

**Limits.** The configuration takes keys only and forwards nothing, as `openssh-server`'s. Ports can be forwarded
where it says so; Unix sockets and an agent cannot, since a message here carries no Unix socket
(`docs/kernel/ipc/api.md`). There are no login records (`utmp`).

The process without rights also puts a seccomp filter on itself: a system call that it does not need ends it.

**rsync.** The server has an rsync of its own, so `rsync -a folder/ root@host:folder` and the other way need no
`rsync` here. The configuration leaves it off; this line in `/etc/ssh/ceesshd_config`, then `svc stop ceesshd` and
`svc start ceesshd`, turns it on:

    Subsystem rsync internal-rsync

An upgrade of the package replaces that file. It follows no symbolic link in a path: the musl sysroot has no
`linux/openat2.h`, so CeeSafe's library opens the folders one by one, with `O_PATH`, which the Linux personality takes
since 2026-12-26 (`docs/compat/linux/design.md`). Before 0.1.6 it did not work here.

**A key for one folder.** Since 0.1.8 a line in `authorized_keys` can give a key this rsync in one folder and nothing
else, with no change to `/etc/ssh/ceesshd_config`:

    command="internal-rsync -d /srv/backup/laptop",restrict ssh-ed25519 AAAA... laptop

For that login the folder is `/`: `rsync -a x/ root@host:/x` writes to `/srv/backup/laptop/x`. With `-R` before `-d` it
can only read. A shell, a command, sftp, `..` and links that lead out of the folder are refused. ceessh's
[`docs/RSYNC.md`](https://github.com/CeeSafe/ceessh/blob/v0.1.10/docs/RSYNC.md) says what it does not protect from.

## Tests

`make test-ports`, step t (`tests/boot/ports_test.py`), which also copies a tree there and back with each `rsync` the
host has, and tries to leave the folder with a key for one. ceessh's own tests run against OpenSSH's, dropbear's and
PuTTY's clients, against rsync's, and against clients that break the protocol.

ceessh writes its host key with CeeSafe's `File.write`, which sends first and writes when told `ENOTSOCK`. The Linux
personality said `EBADF` for a socket call on a file until this port (`compat/linux/lxsock.cee`, `noSock`;
`tests/linux/lxtest.c`).
