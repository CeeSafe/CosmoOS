# /sys: invariants

**Y1. Every path here is one of Linux's, in Linux's format.** A fact that only
this system has is a `sysctl` name, never a file here (`/proc`'s P2 and P4). Check:
review, against `row`'s table; `lxsysfs` passes on Linux with the same
expectations.

**Y2. Nothing here changes anything, and nothing is kept.** No file has a write
operation, a text is made at each read and freed at its end, and no lock is held
between two calls. Check: `test_sysfs` counts every allocation and vnode back;
`lxsysfs` is refused a write.

**Y3. A listing and a lookup agree.** What a directory lists is found by that
name, with the same inode number and type, and `..` leads to the directory that
listed it; a listing that stops and goes on gives the same names. Check:
`test_sysfs`'s `walk` over the whole tree. `class/block` is the exception: it lists
partitions, whose `..` is their disk's directory, as Linux's links lead there.
