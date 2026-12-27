# /sys: design

`kernel-services/filesystem/sysfs/sysfs.cee`. Programs made for Linux look under
`/sys` for what machine they are on: `lscpu`, `lspci`, `lsblk` and `numactl`
print it, the C library counts processors there, Go's and Java's runtimes and
memory allocators read how large a huge page is, Node and Python list
interfaces, and an installer asks whether the machine started by UEFI.

`/proc`'s design had left it out, since `sysctl` holds the same facts. It does,
under names no Linux program knows. So the rule is `/proc`'s P4 again: **what is
here is Linux's**, a fixed list of its paths in its formats, for the programs
that read them. Nothing of this system's own is added, and nothing is written
here: a setting is `sysctl`'s, an interface's is netlink's or `netctl`'s.

## What there is

| Path | What it says | From |
|---|---|---|
| `devices/system/cpu/` | `online`, `possible`, `present`, `offline`, `isolated`, `kernel_max`; `cpuN/topology/` | `cpu_count`, `cpu_online` |
| `devices/system/node/` | one node with every processor and all memory | the same, `pmm_get_stats` |
| `class/net/IF/` | address, MTU, flags, state, index, type; `statistics/` | `netif_info_by_name` |
| `block/DISK/`, `block/DISK/PART/`, `class/block/` | size, first sector, number, read-only; `queue/` | `blkctl_device`, `/dev/blkctl`'s list |
| `bus/pci/devices/0000:BB:DD.F/` | vendor, device, class, revision, `uevent` with the driver's name, the first 256 bytes of `config` | the device model's PCI bus |
| `class/dmi/id/` | the machine's maker, model, serial number, UUID and firmware, as far as the firmware says | `smbios_field_text` ([SMBIOS](../../../drivers/acpi/design.md)) |
| `firmware/dmi/tables/` | the firmware's tables as they are, for `dmidecode` | `smbios_raw` |
| `class/tpm/tpm0/` | the TPM's version, 2, and its SHA-256 registers, `pcr-sha256/0` to `23` | `tpm_register` ([the TPM](../../../drivers/acpi/design.md)) |
| `kernel/mm/transparent_hugepage/` | `never`, and the size one would have | this kernel makes none |
| `firmware/efi/fw_platform_size` | 64: every machine here starts by UEFI | |
| `fs/cgroup/` | an empty directory, on which `/etc/rc` mounts `cgroup2` (`docs/kernel/process/cgroups.md`) | |

Each processor is a core of its own in one package. Linux says which of them
share a core; this kernel does not ask the processor, so a program that wants one
thread to a core starts too many on a machine with two threads in each.

Where Linux has a symbolic link to the device itself (`class/net/eth0`), this has
the directory: there is no `devices/pci0000:00/`. A program that follows the link
to learn an interface's PCI address does not learn it.

A serial number, the UUID and the tables are for the superuser alone (mode 0400), as on
Linux. A machine whose firmware has no tables has neither `dmi` directory, and a field
that its firmware does not have has no file. A machine with no TPM has no `class/tpm`.

Block devices have major number 259, Linux's for those without one of their own,
and the minor that their file in `/dev` has (`stat`'s `st_rdev`,
[Disks as files](../../vfs/design.md)).

## How

A vnode holds what it is (a place in the table of names) and whose it is: an
interface's or a disk's name, a processor's or a PCI device's number. The table is
a function, `row`, of a directory, a thing and a name. Six directories list the
machine's own names after the table's: `ownName` gives the one at a position.

A file's text is made at every read from the owners' lists and copied from the
offset, so a file held open tells the present, and one of a device that has left
is `-ENODEV`. A program that reads a text in pieces can get pieces of two texts,
as on Linux. Every file says it has 4096 bytes, as there, but for a PCI device's `config` and the
firmware's tables, which have the size they are.

A listing goes by position, so a device that comes or goes meanwhile can be
listed twice or passed over; no list is held between two calls.

## Mounting

`/etc/rc` makes `/sys` if it is not there and mounts it. The kernel does not do it
as it does for `/proc`: an installed system from before this has no such
directory, and a mount that cannot move to the new root would stop the switch.
