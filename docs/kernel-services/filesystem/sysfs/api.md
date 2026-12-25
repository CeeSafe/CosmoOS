# /sys: API

`mount -t sysfs sysfs /sys`, which `/etc/rc` does. `statfs` answers `f_type`
0x62656572, Linux's.

| Answer | When |
| --- | --- |
| `ENOENT` | no such name, or a device that has left |
| `ENODEV` | a read of a file whose device has left since it was opened |
| `EACCES`, `EROFS` or `EINVAL` | any write |

Every file is mode 0444 and says it has 4096 bytes (`config`: 256); its text is
shorter and ends in a newline. A set of processors is a list (`0-3,6`) in the
files whose name ends in `list` and in `online` and its neighbours, and else
Linux's hexadecimal words. Sizes and starts are in units of 512 bytes, whatever
the disk's sectors are.

In the kernel: `sysfs_init()` registers the type at boot; `blkctl_device(i, out)`
(`blkctl.cee`) gives block device `i` as `/dev/blkctl` lists it.
