# A firmware that never comes back from a restart, 2026-12-23

## Finding

An x86-64 CI job of PR #622 failed in `test-snapshot`: `rollback: no /etc/rc
of the boot after the rollback before the deadline`. It is the sixth failure
of its kind since October ([flakes](../testing/flakes.md), backlog TEST-21).
In each whose log was read, the kernel wrote `reboot: restart through the ACPI
reset register`, reset the machine, and OVMF cleared the screen five times and
printed nothing more, until the test's deadline minutes later.

OVMF does the same now and then when QEMU starts. There, the boot tests stop a
machine whose loader has not spoken in 30 s and start it once more
(`tests/boot/firmware_stall.py`). A restart inside one QEMU had no such rule.

## What changed

- `firmware_stall.AfterRestart`: the rule. The kernel's last line, then 30 s
  of nothing but escape sequences, is a stall; the machine is to be reset once
  more, once in a boot. Any text after the line, the loader's banner or
  another, ends the watch. A second stall fails the test as before.
- `install_test.Boot`, which every test of more than one boot uses, watches
  its log in a thread of its own, whatever the test waits for. On a stall it
  writes down the processors' registers (`boot-NAME-restart-stall.log`), gives
  the deadline back the time that was lost, resets the machine through QEMU's
  monitor, and says so in the job's log, with where each processor stood.

The reset repeats one the kernel has just made. Nothing of the guest has run
between the two, and its disks were synced before the first, so the test sees
the restart it asked for. No deadline is longer for a machine that did not
stall, and a kernel that stops anywhere after the loader's banner is not
covered: that still fails.

## Proof

- `tests/boot/test_firmware_stall.py`: the rule on a fake clock, seven logs;
  `tests/boot/test_stall_diag.py`: the watch against a fake monitor.
- `tools/restart-stall-probe.py`, with a real QEMU. The stall itself comes
  once in hundreds of restarts, so the probe makes its like: it stops the
  machine the moment the kernel has written its last line.

| | |
|---|---|
| `--old` (no watch) | nothing comes, for the 60 s it waits |
| fixed | reset after 30 s; the second boot's prompt 40 s after the stop |

## Not done

- Why OVMF stops is still not known. The registers kept from the next stall
  are what there was not before.
- The boot test's own harness (`run_boot_test.py`) has no restart inside a
  boot, and is as it was.

## Validation

On an x86-64 Linux host, QEMU's TCG, 2026-12-23: the two tests and the probe
above, `make check-docs`, and `scripts/cee-share.py --gate` against `f3364261`
and `origin/main` passed. Nothing that is built changed. GitHub's own checks
run every test that uses it.
