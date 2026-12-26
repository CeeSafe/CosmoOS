# The loader signed for UEFI Secure Boot

2026-12-24, branch `secure-boot`. Backlog BOOT-2 closed, BOOT-15 opened.

## Before and after

| | Before | After |
|---|---|---|
| Firmware with Secure Boot on | refuses CosmoOS | starts an image whose certificate it was given |
| A loader somebody else put on the disk | started | refused by the firmware |
| Whether Secure Boot is on | not known | the boot log, `sysctl kernel.secure_boot` |
| An upgrade to a loader by another key | would leave a machine that does not start | refused before anything is written |

## How it is done

[The design, "Secure Boot"](../boot/design.md). The signature, the certificate and the
keys are `scripts/efisign.py`'s, in Python's standard library, as `modsign.py` is: the
build needs no new tool, and a signed loader is a function of its inputs. The boot
protocol's version does not change: `secure_boot` takes a word that was reserved and 0.

The loader's search for the ACPI tables moved to CeeSafe with it (`firmware_info.cee`),
and so did the upgrader's test of a loader's key ring (`upgrade_parts.cee`).

## Validation

- `make test-security`, stage `secureboot`: Debian's edk2 firmware with the image's
  certificate starts it; with one byte changed, no signature, or another key's
  signature it does not. The checker is thus the firmware, not this tree's own.
- `openssl smime -verify` accepts the signature, `openssl x509` the certificate and
  `openssl rsa -check` the key.
- `test_upgrade_parts`: the comparison of two signatures.

- Whole boots with four CPUs under QEMU: x86-64 230.6 s, ARM64 291.4 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on release kernels and both processors: `make test-security`; and `make host-test`, with every fuzz target for 1,000 runs.
- The analyser has nothing new to say on either architecture.

## Gaps

- Release images are not signed until the owner makes a key (BOOT-15).
- No machine of metal has started it under Secure Boot.
- `cosmo-upgrade`'s refusal has run in the host test only, not on a system with Secure
  Boot on.
