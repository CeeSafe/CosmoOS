# The audit log: the report (2026-12-23)

Branch `audit-log`. Backlog SEC-2: nothing said who had mounted a disk, set
the clock or changed the network, nor who had tried without the right to.

## What changed

- **`cred_use`** (`kernel/process/audit.cee`) answers as `cred_has` does and
  puts the act on record. Twenty checks that change the machine use it,
  shared by the native and the Linux calls. A change of uid and a refused
  signal are recorded too.
- **The ring** is apart from the kernel's log. The same act of one process
  is told once in ten seconds, and different ones are held to 32 at once and
  eight a second; what was left out is counted.
- **`/dev/audit`** gives whole records to root with `PRIV_SYS_ADMIN`.
- **`klogd`** keeps them in `/var/log/audit`, not by way of `/dev/log`,
  where any user can send any line.

`docs/kernel/security/design.md`, "The audit log", has the list of what is
recorded and what is not.

## Limits

- File permission refusals are not recorded.
- The record says that the right was there, not that the operation worked.
- Root with every privilege can change the file. Keeping it elsewhere (a
  remote syslog) is not done.
- A restart of `klogd` tells again the records the kernel still has.

## Tests

- `test_audit` (host, ASan and UBSan): what a record says, names that hold
  control characters, one act 5,000 times and a thousand different ones at
  once, four readers with buffers from one record to the whole ring behind a
  writer that laps the slowest, and the device.
- `test_syslogd`, "syslogd -k": the records in the file and not in the
  socket.
- `make test-net-login`, step l: a user's refused `mount`, the change of
  user by `su` and root's `hostname` are on record, and that user can read
  neither the device nor the file.

- Whole boots with four CPUs under QEMU: x86-64 223.0 s, ARM64 294.2 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
