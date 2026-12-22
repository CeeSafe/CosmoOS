# ceessh: an ssh server in CeeSafe, as a package, 2026-12-22

Asked for by the owner on 2026-12-22: an ssh server with OpenSSH's
features, written in CeeSafe, to take the place of the C one. It is
developed in a repository of its own (`CeeSafe/ceessh`), for
Linux, CosmoOS and Windows. This unit packages it for CosmoOS. Not a
roadmap milestone.

## Decision

- **An optional package.** dropbear stays the base system's server and
  `openssh-server` stays a package. ceessh is new code that reads what
  strangers send, and nobody but its authors has reviewed it.
- **Built from generated C.** ceessh needs ceesafec 0.95.118 and the
  kernel's pinned one is 0.95.69. Its archive holds the C that 0.95.118
  generates from ceessh, `ceetls` and CeeSafe's library, so the port is a
  C build, as the other ports are. It comes from `dist/` in ceessh's
  repository, by commit and SHA-256.

## What changed

| Change | Where |
|---|---|
| The port: recipe, package, service file, start script, configuration | `ports/ceessh/` |
| Its acceptance test, step t of `make test-ports` | `tests/boot/ports_test.py` |
| LX-30: a socket call on an open descriptor that is no socket is `-ENOTSOCK`; on a closed one `-EBADF`, as before | `compat/linux/lxsock.cee` (`noSock`, `sockOfErr`) |
| LX-31: the temporary mask of `ppoll` and `pselect6` ends with the call when no signal came | `kernel/syscall/syscall.cee` (`syscallDispatch`) |
| Both checks, and a probe that shows them fail without the fixes | `tests/linux/lxtest.c`, `tools/ceessh-linux-probe.py` |
| The port in CI's cache key and in the reproducibility check | `.github/workflows/ci.yml`, `scripts/check-reproducible.sh` |

## The two defects

**LX-30.** CeeSafe's `File.write` sends first and writes when told
`ENOTSOCK`. The personality answered `EBADF`, so a Linux program written
in CeeSafe could write to no file, and `ceesshd -K` could not write a host
key.

**LX-31.** `signal_set_blocked_saved` puts a call's temporary mask on and
records the old one, and only `signal_deliver` put the old one back. The
return path called that when a signal was pending. After a `ppoll` that
ended by itself the temporary mask stayed, and the frame of the next
signal's handler recorded it as the mask to return to. OpenSSH's `sshd`
blocks SIGTERM outside its `ppoll`: it met this in step s, and `svc stop
sshd` then left it running, so ceesshd could not take port 22. The return
path now also delivers when a mask is waiting to be put back.

## Tests

All in a cloud container (four cores, no KVM; Ubuntu 24.04's clang
18.1.3), with Ubuntu 26.04's QEMU 10.2.1, two QEMUs at a time.

Under that QEMU the NVMe controller answers no command, so **every boot
below is a harness FAIL for its three or four `nvme0` markers, and the debug
ones for `SNAPTEST` too, whose pool is on that disk**. It is not this
change: main fails the same way here, and so does v1.1.3's released image
(backlog DRV-25). "Passes but for NVMe" means that nothing else was missing.
Branch CI has QEMU 10.0.13, where the controller works, and has to show the
rest.

| Run | Result |
|---|---|
| `make test-ports` (steps a to z), x86-64 and AArch64 | PASS |
| The checks alone, against main's kernel (`QEMU_SMP=2`, both architectures) | `LINUXTEST: FAIL (5 checks)`: the mask after the `ppoll`, and `sendto`, `recvfrom`, `bind` and `listen` on a directory |
| `tools/ceessh-linux-probe.py --old`, both architectures | PASS: the same five checks fail, and no other |
| `tools/ceessh-linux-probe.py`, both architectures | PASS: none fails |
| `make host-test`, `make fuzz`, both architectures | PASS |
| `make cee-check`, `cee-share.py --gate`, `make check-docs` | PASS |
| Debug `make test`, x86-64 and AArch64, at `QEMU_SMP=1`, `2`, `4` | passes but for NVMe |
| `test-smp2`, both | passes but for NVMe, on the second run; the first failed `net-accept-order` (NET-31) |
| `test-harness-retry`, both | passes but for NVMe |
| `test-chaos`, both | passes but for NVMe; x86-64 failed `sched-migrate-refuses` once in three runs (flakes.md, 2026-12-22), and AArch64 `net-accept-order` once in two |
| Release `make test`, both | passes but for NVMe |
| `make analyze` | the gate has no baseline for clang 18; CI's has to say |

The first `test-harness-retry` and `test-chaos` runs, in a new output
directory, had no package repository in the boot archive: its file list was
read before the repository was built. With `boot.tar` made again they ran as
above.

Branch CI at `426cd875` (run 51109805121): the ports, boots, busybox,
install, security and reproducible-release jobs passed on both
architectures, so NVMe works there. Of the ten jobs that fail on main at
`0d02069a`, eight failed again with the same message, and the two macOS
guide jobs do not run on a pull request. `net-login test (x86_64)` failed
too, with the message of the known stall in the firmware's RNG call
(flakes.md).

One x86-64 run of the probe stopped at `TLB shootdown ... acknowledged by 2
of 3 CPUs` in the lockup self-tests, beside another QEMU and a build. That
is the entry in flakes.md whose cause was a host that did not run the
machine's CPUs. Run by itself the probe passed.

## Not done

- No outside review, so nothing installs it by default.
- Ports can be forwarded where the configuration allows it. Unix sockets
  and an agent cannot, since a message here carries no Unix socket.
- The Linux personality has no seccomp, so ceesshd's process without
  rights may still make any system call.
- No PAM, Kerberos, smart cards or login records.
