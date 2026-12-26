# An encrypted root that the TPM unlocks

2026-12-24, branch `tpm-unlock`. Backlog BOOT-9 closed.

## Before and after

| | Before | After |
|---|---|---|
| An encrypted root that starts by itself | a key file on the ESP, which protects nothing from whoever has the disk | the machine's TPM gives the key, to the system it was made for and once per start |
| The disk in another machine, or beside another system in this one | with a key file: open | closed |
| After an upgrade | | the passphrase, once |

## How it is done

[The design, "A key that the TPM keeps"](../userland/design.md). Two programs' worth of
CeeSafe: `userland/lib/tpm2.cee` makes the chip's commands (a storage key, a sealed secret
with a policy of registers, a policy session), and `userland/system/cosmo-tpm.cee` has
`enroll`, `boot` and `renew`. init runs `cosmo-tpm boot` where it ran `cosmo-key unlock`,
and also where there is no root to unlock. The pool's format does not change.

## What the tests found

- The start right after enrolling asked again. Register 4 holds more than the loader: the
  firmware adds which boot entries it tried, and the loader makes itself an entry on an installed
  system's first start. So does every upgrade change what the chip saw. Hence `renew`: a
  passphrase that was typed is the consent to what was started.
- The live system is a thief's tool: a copy of the installed disk's ESP, on a disk with no
  root, ends in its shell with the same loader, kernel, archive, command line and boot
  entry, so all the registers agree. Only register 11, which init extends
  before it goes on, stops its shell from asking. The test's `thief` is that attack.

- On ARM64 `scripts/qemu-run.sh` kept one enlarged copy of the firmware beside the disk and
  used it for any other firmware too, so a disk booted once without Secure Boot could not be
  booted with it. There is one copy for each firmware now.

## What the review found

- The slot was known by its cost of 8 KiB, which `cosmo-key change --memory 8` could give a
  passphrase's before: such a root would have asked for nothing and stayed closed. It is known
  by its two lanes now, which no other slot has, and `--memory 8` is allowed as before.
- Enrolling again wrote the new slot first, so a chip or an ESP that then failed left a root that
  asked at every start. The chip seals before anything is written, and the old slot comes back
  when the ESP fails. The boots `unwritable` and `kept` are that case.

## Validation

- `make test-tpm-unlock`, fourteen boots with swtpm, three of them for Secure Boot: pass on x86-64 (each 10 to
  21 s) and ARM64 (14 to 21 s).
- `tpm2.cee` on the host against swtpm: what was sealed comes back the same 20 times; with
  other registers named, after register 11 is extended, and with a byte of the sealed
  strings changed, the chip refuses, each with its own code.

- Whole boots with four CPUs under QEMU: x86-64 267.3 s, ARM64 346.0 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits. They were on the tree before the two fixes of 2026-12-26 below this one, which have whole boots of their own.
- Passed as well, on release kernels and both processors: `make test-tpm-unlock` (on ARM64 with the firmware of Ubuntu 24.04 and of 25.04), `make test-encrypt`, `make test-fsck` and the changed pages of the guide; and `make host-test`, with every fuzz target for 1,000 runs. `test-be`, the last part of `test-encrypt`, ran out of time once on x86-64 with other work on the same host, and passed when it ran again.
- The analyser has nothing new to say on either architecture.

## Gaps

- No real machine has been tried.
- The secret crosses the bus in the clear; a session with encrypted parameters would close that
  for a chip that is only listened to.
