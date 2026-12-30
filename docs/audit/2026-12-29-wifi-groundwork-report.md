# Wi-Fi's groundwork

2026-12-29, branch `wifi-groundwork`.

The owner asked for Wi-Fi on the laptop that CosmoOS was tried on, an MSI GE60 2PC, whose adapter is an Intel 3160
(`8086:08b3`, subsystem `8086:0070`). It is outside the 1.3 roadmap. This is the first unit of backlog DRV-48: what the
kernel needs before any Wi-Fi code, none of it Wi-Fi's own. The Wi-Fi layer, the driver and the `wifi` command follow in
units of their own, scanning first in the layer and in the driver, so that the adapter itself is tried early.

## What was missing

Read in the tree at `c28ac20`:

- **A driver cannot read a file.** Drivers are modules, and a module's exports hold no file call. The 3160 does nothing
  until its driver has sent it a program of Intel's, about a megabyte, which no driver should carry in its own text.
- **An interface is up or down, and nothing between.** `NETIF_UP` means "the administrator turned it on" and "packets go"
  at once. An Ethernet driver registers with the cable's state unknown and the stack asks for an address straight away. A
  Wi-Fi interface is turned on long before it has joined a network, and loses and finds its network while it stays on.
- **WPA2 needs hashes and a cipher that the kernel did not have.** The kernel has BLAKE2b, SHA-256 and SHA-512, ChaCha20
  and AES-XTS's AES in the storage path. WPA2 fixes its own: PBKDF2 over HMAC-SHA1 for the key from the passphrase,
  HMAC-SHA1 for the handshake's keys and its check, AES key wrap for the group key, AES-CCM for every frame.

## What is done

**Firmware files** (`kernel/device/firmware.cee`). `firmware_load(name, &fw)` reads `/lib/firmware/<name>` whole into
kernel memory, `firmware_release` gives it back. Both are exported to modules. A name is letters, digits, `.`, `_` and
`-`, at most 63 of them, not beginning with a dot, so a driver cannot be made to name a path. What is not a regular file
is refused (`-EISDIR`), an empty one (`-EINVAL`), one of more than 4 MiB (`-EFBIG`; the 3160's is under 1 MiB). A driver
calls it when its interface is first used, not at probe: modules load from the boot archive before the root is mounted.
OpenBSD's `loadfirmware(9)` is the model, as its `iwm(4)` uses it (`iwm_read_firmware`).

**A link that comes and goes** (`kernel-services/network/netif.cee`). Two new flags: `NETIF_NOCARRIER`, the driver's, and
`NETIF_DORMANT`, "turned on, no link". `NETIF_UP` keeps the meaning every reader of it relies on, "packets go", and is
computed from the two. `netif_set_carrier(nif, on)` is the kernel's call (not a module's: the Wi-Fi layer, which is in the
kernel, will call it for its drivers). When the link goes, routes and neighbours go as they do for `ifconfig down`; when
it comes, DHCP starts again from nothing (`dhcp_client_restart`), since the network joined may be another one, and IPv6
begins again. An interface registered without a link asks for no address until it has one. Linux's programs see what
Linux shows: `IFF_UP` without `IFF_RUNNING`, operstate `dormant` (`compat/linux/netioctl.cee`, `rtnetlink.cee`,
`sysfs.cee`). `ifconfig` prints "no link". No Ethernet driver reports a lost cable yet; that is NET-42.

**WPA2's hashes and ciphers** (`kernel/security/sha1.cee`, `aes.cee`). SHA-1, HMAC-SHA1 and PBKDF2-HMAC-SHA1; AES-128 in
both directions, CCM (RFC 3610, a nonce of 7 to 13 bytes, an even tag of 4 to 16) and the key wrap of RFC 3394. AES is
written without tables: the state is eight rows of bits, two blocks to a word, and the S-box is the inverse in GF(2^8)
computed (four multiplications, seven squarings) and the affine map. Nothing is indexed by a key's byte, so the time a
block takes tells nothing about the key, and no table can be read by a neighbour through the cache. The cost is speed:
about 40 Mb/s of CCM on one core of the build machine, enough for the first version's rates (54 Mb/s at most on the
air, less in practice). The adapter can do CCMP for a station's own frames itself; using that is the driver's unit.
SHA-1 is there because WPA2 names it, and `docs/kernel/security/design.md` says that nothing else may use it.

**`crc32c.h` generated.** The gate lets no tree gain hand-written C. This unit adds two lines to each of `selftest.c`
and `selftest.h`, five to `netif.h` and three to `dhcp.h`, and a floor of five lines for the two exports
(`firmware_floor.c`). `kernel/include/kernel/crc32c.h`, 17 lines by hand, is generated from `crc32c.cee` now, which
carries its comment. `python3 scripts/cee-share.py --gate c28ac20`: no tree has more C than before.

## What was found on the way

- **CeeSafe**: a `*u8` field of an exported `@repr(C)` struct is written `uint8_t *` in the generated header, and an
  importer's `*u8` for the same field asserts `uint8_t const *`. `struct firmware`'s `data` is `*mut u8` on both sides
  for that reason, though no driver should write to it. For CeeSafe's own list.
- **The boot tests need QEMU 9.2 or later**, as `ci.yml` says. Ubuntu 24.04's 8.2.2 boots the system and runs every
  self-test, and then fails the markers of NVMe, the IOMMU and the virtualization tests. The runs below used QEMU
  10.0.13, built from its source.

## After review

Two findings of the review on the pull request, both right. The pull request was merged before they were read, so
they are fixed in one that follows it.

- **A link that comes while the interface is set down.** `netif_set_carrier(true)` asked for the address only of a
  dormant interface, and `netif_set_up(true)` only kicks a client that is there. An interface that joined its network
  while it was set down therefore had no DHCP client when it was set up, and never an address. The address is now
  asked for when the link comes, set up or not (nothing is sent while it is down; setting it up kicks the client, as
  for an interface registered down with a link). Test: `test_carrier` in `tests/host/test_netif.c`.
  `tools/carrier-down-probe.py` runs it; with `--old`, which puts the old condition back in a throwaway worktree, the
  test's checks of it fail (no client is started), built for either architecture.
- **A name under /lib/firmware that is no file.** `firmware_load` opened the name and looked at what it was after.
  A named pipe's open waits for a writer, so a pipe under a firmware's name made the driver's start wait for ever.
  The name is now looked up first and only a regular file is opened. Test: the kernel self-test `firmware` makes a
  named pipe under /lib/firmware and has a second thread ask for it, with two seconds to answer `-EISDIR`; a load
  that is still waiting then is let go by a writer of the test's own, and the test fails. `tools/firmware-pipe-probe.py`
  boots it; with `--old`, which reverses the fix in `firmware.cee`, the self-test fails with "a named pipe under a
  firmware's name was opened", on both architectures.

## Tests

`tests/host/test_wpa_crypto.c`, in `make host-test`, ten tests:

- SHA-1 against FIPS 180-4's examples and a million `a`; lengths around the padding's two cases, whole and a byte at a
  time, give the same digest;
- HMAC-SHA1 against RFC 2202, PBKDF2 against RFC 6070 and IEEE 802.11-2020 J.4.2's passphrases;
- AES against FIPS 197 (appendices B and C.1), and each of the 256 bytes through the computed S-box and back;
- CCM against RFC 3610's vectors; with CCMP's nonce of 13 bytes and tag of 8, every length of text from 0 to 70 with 37
  lengths of associated data from 0 to 40: sealed, opened, and refused with one bit changed in the text, the tag, the
  associated data or the nonce, the text zeroed on refusal; lengths the mode has no form for refused with nothing
  written, and the longest associated data with no text at all taken;
- the key wrap against RFC 3394, every length a group key's message can have, refused after any change and under
  another key.

`tests/host/test_netif.c`, "a link that comes and goes": registered without a link, an interface is dormant, asks for no
address and sends nothing; the link comes, and DHCP and IPv6 start once; it goes, and the routes and neighbours are gone
and waiters are told; it comes again, and DHCP starts from nothing; `ifconfig down` and `up` in between keep the driver's
word. The digest of everything the older tests see is the same as before (`0xb996639dafae2bac`).

`tests/host/test_dhcp.c`, "dhcp restart": without a client nothing is made; with a lease the address goes at once, the
one client sends a DISCOVER with a new number and no address, and takes the lease it is offered; the same while it is
still asking.

In the kernel (`SELFTEST`): `wpa-crypto`, one vector of each primitive as built for the target; `firmware`, a file of
70,001 bytes written and read back through the call, each refusal above, a file of exactly 4 MiB taken and one byte more
refused.

Outside the tree, while it was written: 6,160 random cases of all six primitives compared with Python's `hashlib` and
`cryptography` (OpenSSL's): none differed.

## Validation

Run where this was written, a four-CPU x86-64 Linux machine without KVM, with clang 18.1.3 and QEMU 10.0.13 built from
its source (boots are emulated, so the times say nothing about the system):

- `make host-test`: every test passes. `make fuzz FUZZ_RUNS=50000`: no failure. `make cee-check`: the generated files
  match their sources. `make check-docs`. `python3 scripts/cee-share.py --gate c28ac20`.
- x86-64, debug: `make test` with four CPUs (250.7 s), `test-smp2` (248.3 s), `test-smp1` (213.7 s), `test-chaos`
  (244.3 s), `test-harness-retry` (250.9 s), `test-crash` (165.5 s); the network harness passes in each. Release: build
  and `make test` (18.5 s).
- AArch64, debug: `make test` with four CPUs (313.5 s), `test-smp2` (250.3 s), `test-smp1` (221.1 s), `test-chaos`
  (307.1 s), `test-harness-retry` (334.7 s). Release: build and `make test` (23.5 s).
- `make analyze` on x86-64: the analyser has nothing to say about a file of this unit, and the checks of vector
  registers and of indirect calls pass. Its gate stops before comparing, because the baseline is reviewed for CI's
  compiler and not for this machine's clang.

Left to branch CI: the analysis gate on both architectures, the reproducible build, and the acceptance tests that a
pull request runs.

## What could not be tested

Nothing here touches the adapter, so nothing here could be tried on the laptop, and nothing needed to be. No driver calls
`firmware_load` or `netif_set_carrier` yet: they are tested as far as their callers' tests and the self-tests reach, and
their first real use is in the next two units.
