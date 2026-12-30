# Known limitations

What CosmoOS 1.0 does not do, or does differently from what you may
expect. Each item names where it is recorded; the work that remains
after 1.0 is in [`docs/plan.md`](../plan.md), and the full list of known
gaps in the [deferred-work inventory](../audit/2026-09-deferred-work-inventory.md).

## Machines

- **QEMU is the tested platform.** x86-64 on `q35` and AArch64 on `virt`
  are tested by CI; there is no physical hardware matrix. Since v1.0.1
  the AArch64 image boots on Parallels Desktop 27 on Apple Silicon, and
  since v1.0.3 installs on its NVMe disks and has a network there; its
  SATA disks are not seen ([Tested platforms](platforms.md)). Out of scope for 1.0
  ([roadmap](../roadmap-1.0.md)): GPU and display beyond a text console (on
  the firmware's framebuffer, or a virtio-gpu adapter at the display's
  own size: no 3D; one program at a time can have the screen, and no
  desktop comes with the system), CPU and memory
  hotplug (PCIe disks can be added and removed since v1.0.11), NUMA, more than 64 CPUs, huge pages, live migration,
  RAID-Z, eBPF, and the Intel VMX backend on hardware.
- **Randomness from the weakest source last.** The pool seeds from the
  CPU's random instructions, the firmware's `EFI_RNG_PROTOCOL` or a
  virtio-rng; with none of them (Parallels Desktop) a timing-jitter source
  seeds it, credited conservatively (docs/kernel/security/design.md §6).
  `random.jitter=off` on the command line turns that off, and the pool
  then never seeds there. The commands in this guide add `-device
  virtio-rng-pci`.
- **The clock is kept in step only if you ask.** The wall clock is set at
  boot from the RTC or, with none (Parallels), the firmware's time. Root can
  set it (`date -s`, `hwclock -w` where there is an RTC), and `ntpd -q` sets
  it once from a server. The `ntpd` service keeps it in step, but no
  system starts it by itself: `cp /usr/share/svc/ntpd /etc/svc/` and
  `svc start ntpd`, with the servers in `/etc/ntp.conf`. There is no time
  zone, and leap seconds are not inserted.
- **Wi-Fi on one adapter,** the Intel 3160, and only with Intel's firmware
  file in `/lib/firmware`, which the image does not carry: `wifi join
  NAME`, on networks with WPA2 and a passphrase, or open ones. No
  Bluetooth.
- **Sound is played, not recorded,** on Intel High Definition Audio and USB
  speakers. Of several cards the one plugged in last plays
  ([how](shell.md#sound)).

## Boot and security

- Verified boot covers the loader's three files (kernel, boot archive,
  command line). On the root filesystem **programs are verified only when
  you ask for it** ([Privileges](privileges.md#only-signed-programs)), and
  settings are not. An older signed
  release is refused only once a release with a higher security version
  has run ([Upgrading](upgrading.md), "When an older system is refused").
- **Measured boot records and refuses nothing** by itself
  ([Installing](installing.md), "Measured boot"). An encrypted root can have
  the TPM keep its key, with the limits [that page](encrypted-root.md) gives.
- **Release images are not signed for UEFI Secure Boot.** They start with
  it off. An image you build is signed with a key of your own, which you
  enroll in the machine ([Installing](installing.md), "Secure Boot").
- **A program that isn't position-independent has a fixed address.** The
  kernel and its view of memory start at random ones at each boot (KASLR).
  User-space ASLR covers
  the stack, heap, `mmap` and position-independent programs, which all of
  the system's own are; one that isn't (`ET_EXEC`, which `cc -static`
  makes) loads at its fixed address.
- **One user, root.** Privileges, not uids, separate what processes may
  do ([Privileges](privileges.md)). A root session holding fewer
  privileges can still rewrite files in `/etc` that a later boot runs
  with all of them, unless [only signed programs run](privileges.md#only-signed-programs).

## Shell and commands

- The commands are the BusyBox applets listed in [the shell
  page](shell.md). `/sys` has processors, disks, network
  interfaces and PCI devices, and nothing in it can be written. (Hard links, `ln` without
  `-s`, work since roadmap 1.2 A2.)
- `/proc` has the process directories and a fixed set of system files
  (`meminfo`, `stat`, `loadavg`, `uptime`, `mounts`, `version`,
  `cpuinfo`, `filesystems`, `swaps`, `partitions`). A process's nice value weighs its threads' share of a CPU
  but does not move them between CPUs (the balancer counts threads, not
  weights), and its user/system split of CPU
  time is sampled by the 250 Hz tick (the total is exact); `ps`'s `TT` column is a pair of Linux device numbers (`5,1`
  for the console), since devices here have none of their own; and a
  process's `environ` is what exec gave it, not what it has since written
  over (inventory §13).
- The terminal driver honours the common modes (canonical input, echo,
  signals, raw mode, window size); most other termios flags and control
  characters are accepted and ignored (inventory 1.4).
- Swap goes to a disk or a partition, not to a file, and what is in `/tmp` stays
  in memory ([Swap](shell.md#swap)).

## Networking

- A USB network adapter works when it speaks USB's standard Ethernet class,
  CDC-ECM, in one of its configurations, on a USB 3 (xHCI) port. Adapters built
  on Realtek's RTL8153, which are most of the gigabit ones, are made that way;
  none has been tried yet (backlog DRV-30). Adapters that offer only the newer
  CDC-NCM or their maker's own protocol, and Wi-Fi sticks, do not work.
- **`wget`'s certificate authorities are fixed** in the image
  (`/etc/ssl/certs/ca-certificates.crt`, as built); nothing updates them,
  and there is no certificate revocation check
  ([Networking](networking.md)).
- The address comes from DHCP, or by hand from `ifconfig`; the DHCP client does no ARP probe or DECLINE, no INIT-REBOOT and
  no RELEASE (inventory 2.5).
- IPv6 configures itself from the network's routers, or by hand
  (`ip -6 addr add`, `ip -6 route add`), and the firewall judges it
  (`vmctl filter`). There is no DHCPv6 and no forwarding between
  IPv6 networks, a guest's included. TCP has no ECN (inventory
  2.5).
- ssh is dropbear with **key login only (Ed25519 or RSA), root only**;
  no port forwarding ([ssh](ssh.md)).

## Storage

- A file that LZ4 compresses (text, logs, most programs) is written
  compressed for its first 96 MiB and plain after that, so it can be as
  large as the pool: on a 1 GiB pool the largest such file was 124 MiB
  on v1.0.13 and is 1016 MiB on v1.0.14, the pool full. A file written
  with an `fsync` after every 32 KiB, or one with a hole between every
  two records (a sparse image, a virtual machine's disk), passes the
  4096 runs a file's map holds as a list. From format version 16 its
  map is then kept as a tree and the file goes on; the pool becomes
  format 16 at that write, which CosmoOS 1.1.3 and older cannot mount
  (the console says so, and on the root it ends a rollback to such a
  release, as a name longer than 47 bytes does). On a pool that cannot
  become format 16 (below format 11, or encrypted with a key block of
  the first kind) the write is refused as before (`File too large`),
  with nothing already written lost. Before v1.0.14 that write was not
  refused, and what was written past about 128 MiB was lost (backlog
  CFS-32, CFS-40). Data that does not compress (already compressed, encrypted
  before it was written) has no such limit; with it a file can reach
  1000 GiB, 125 GiB on an [encrypted root](encrypted-root.md).
- A read-only mount still writes the replay of an interrupted free or
  orphan record, as a journalling filesystem replays its journal.
- A rollback to a snapshot takes effect at the next boot (or the next
  mount of another filesystem), not in the running system
  ([Snapshots and rollback](snapshots.md)); a clone of a clone, and a
  snapshot of a clone, are not possible; no RAID-Z (backlog CFS-13). A
  mirror holds at most four copies (backlog CFS-27), and a copy missing when the pool is
  mounted is rebuilt whole when it returns, not caught up (backlog
  CFS-29; [Mirrors](mirrors.md)).
- FAT and exFAT file systems, Linux's ext2, ext3 and ext4, and the ISO 9660 of
  CDs and DVDs are read, not written. NTFS, XFS, btrfs, UDF and a Linux disk
  under LVM or LUKS are not read. An image in a file cannot be mounted, only one
  on a disk, a stick or a disc (backlog VFS-15), and a disc drive on SATA is not
  driven (backlog DRV-35).
- A root disk that appears late, as one on USB may, is waited for 10
  seconds at most. After that init stays on the live root and says so.

## Packages

- A network repository is fetched whole, file by file: no mirrors, no
  delta updates. Its index's freshness is only as good as the clock, which
  is only right if something sets it (`ntpd`, or by hand)
  ([Packages](packages.md#network-repositories)).
- `cosmo-upgrade --rollback` returns packages and `/etc` only to a boot
  environment, which upgrades made by v1.0.8's `cosmo-upgrade` and later
  take; past an upgrade made by v1.0.7 or older it returns the boot set and
  the base system only ([Upgrading](upgrading.md#boot-environments)). Only
  files under `/root`, `/home` and `/var/log` written after the upgrade
  are kept across a rollback; the root is rolled back at the next boot,
  never while it runs; one pool.

## Linux programs

- Static and PIE Linux binaries for x86-64 and AArch64 run under the
  Linux personality; it is a subset of Linux's system calls, so a
  program that needs a missing one gets `ENOSYS`. Dynamically linked
  musl programs run through musl's own linker, `/lib/ld-musl-$ARCH.so.1`,
  with `libc.so` and `dlopen`. Programs for glibc run once its linker and
  libraries are on the disk, which no package here carries: Ubuntu 24.04's
  SQLite, Redis, nginx and Python were tried on x86-64
  (`docs/audit/2026-12-23-linux-locks-report.md`). Memory that is writable and
  executable is one or the other at any moment, which a JIT (Node's, Java's)
  cannot tell, but code that writes the very page it runs from ends with
  `SIGSEGV`. Native CosmoOS programs stay static.
  Programs with windows open in the desktop ([the desktop](desktop.md)) where
  they speak Wayland; X11 has no server, and nothing draws with a graphics chip.
  What a container is made of is there
  (namespaces, control groups, networks, layers of images), and Podman's own
  build for Linux runs containers from ordinary images with it. There is no
  container tool in a package, and no user namespaces, so it takes root.
