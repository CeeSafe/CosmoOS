# ext2, ext3 and ext4 volumes: testing

- **`test_ext`** (host, ASan and UBSan). `tests/host/ext_images.py` made the
  volumes with e2fsprogs, which is Linux's own: ext2 and ext3 with the old
  map, ext4 with 4 KiB blocks and with 64 KiB ones, and ext4 with 1 KiB blocks
  and its group descriptions among the groups. Each has files in pieces and with holes,
  names in several scripts and of 255 characters, short and long links, a
  directory of 1,200 files with its index and one twelve deep. Two more were
  changed after they were made, and the changes are in their journals alone,
  with a transaction that was never finished after them; `debugfs` writes
  those journals. Everything is read back whole, by path and by listing. Then
  each read and each allocation fails in turn, a journal is damaged one byte
  at a time, and small volumes are damaged at random 12,000 times.
- **`fuzz_ext`**. The input is a list of sectors of a 4 MiB volume. Its seeds
  are the small volumes, two with a journal to read and one with directories
  in a circle.
- **`lxext`**, in every boot test: the small volumes on the test disk, put
  there through its file in `/dev`, mounted by name and by BusyBox's `mount`
  without one, read, refused writes, and unmounted.

The volumes are in the tree, packed (`tests/host/ext_volumes.xz`, 75 KB:
sectors of zeros and of the files' contents, which follow from a number, take
no place in it), so a machine that builds needs no tools for them.
`tests/host/ext_images.py --make` makes them again, with e2fsprogs.
