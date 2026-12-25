# A cloud's own settings at first boot

2026-12-24, branch `cloud-metadata`.

## Before and after

| | Before | After |
|---|---|---|
| The cloud image at Amazon, Google, DigitalOcean or in OpenStack | started, and nobody could log in: it read SSH keys from a seed disk only, which these do not attach | takes the key and the host name that you gave the machine, and `ssh root@ADDRESS` works |

With `ena` and `gve`, which give those machines a network, this is what an image needs to
be of use there.

## How it is done

[The design](../userland/design.md) is in "A cloud's own settings". `cosmo-seed` asks only
on a machine whose firmware names the cloud ([SMBIOS](2026-12-24-smbios-report.md)):
whoever answers at 169.254.169.254 decides who logs in as root.

What a seed applied and how it was recorded is in functions now that both ways use.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 263.4 s, ARM64 337.8 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, the guide's pages against the release image on x86-64.
- - `make test-cloud` passed on x86-64 and ARM64 on a tree with this and the later branches of the line in it.
- The analyser has nothing new to say on either architecture.

## Gaps

- **No machine at a cloud has run it.** The services in the tests were written from what
  the clouds publish of them.
- Microsoft's Azure is not in it: its machines must also report that they are ready, and
  their keys come on a disk with a file system (UDF) that the kernel does not read.
- A key is taken when an instance first starts. One added later in the cloud's console is
  not, and one removed there stays.
- User-data is `hostname` and `ssh_authorized_keys`, as from a seed. A script is not run.
