# ISO 9660 volumes: testing

- **`test_iso`** (host, ASan and UBSan). `tests/host/iso_images.py` made the
  volumes with xorriso and genisoimage, the programs that make most of the
  world's images: with Rock Ridge from each, with Joliet, and with plain
  names. They have a directory of 1,200 files, one twelve deep, names of 240
  characters and in several scripts, links of up to 1,000 characters, a pipe
  and devices. One more is written by hand, for what neither program puts into
  a small volume: a file in three pieces, one with other data kept before it,
  a name and links cut up, a file in stripes, a compressed one, a piece that is
  not whole blocks. Everything is read back whole, by path and by listing.
  Then each read and each allocation fails in turn, descriptions are made
  impossible, and small volumes are damaged at random.
- **`fuzz_ext`** has four of the volumes among its seeds, and reads what has a
  disc's mark as a disc.
- **`lxext`**, in every boot test: two of them on the test disk, mounted by
  name and by BusyBox's `mount` without one (`disc`).
- **`QEMU_USBCD=on make test`** puts one into a disc drive on USB as well, and
  `lxext` mounts it from there (`drive`).

The volumes are in the tree, packed (`tests/host/iso_volumes.xz`, 52 KB), so a
machine that builds needs no tools for them. `tests/host/iso_images.py --make`
makes them again, with both programs.
