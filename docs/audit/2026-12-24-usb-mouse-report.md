# USB mice, and receivers with a keyboard and a mouse

2026-12-24, branch `usb-mouse`. Backlog DRV-36 and DRV-37 opened.

## Before and after

| | Before | After |
|---|---|---|
| A USB mouse | no driver | its motion, eight buttons and wheel go to the program that has `/dev/input` |
| A wireless receiver | its keyboard only | both |
| A keyboard whose endpoint fails once | silent until it is unplugged | asked again after 100 ms |
| Escape on a USB keyboard | nothing: `vi` cannot leave insert mode | Escape |

## How it is done

[The design, "The keyboard and the mouse"](../drivers/usb/design.md). The driver is
rewritten in CeeSafe (`usb_hid.cee`; 311 lines of C are gone). A mouse is driven by what
its report descriptor says, and by the boot protocol only when that is of no use.

`usb_hid` is loaded after the other class drivers, because it now matches every HID that
is not a boot device: a device that is also a disk or a network adapter goes to theirs.

## Validation

- `test_usb_hid`: a simulated keyboard, mouse, receiver, tablet and volume knob; halts,
  removal, no memory; 3,000 descriptors made at random whose reports must come out as they
  went in; 40,000 of noise. Thirteen deliberate faults are each caught.
- In every boot, `hid-mouse`: what the harness does with a mouse must add up in the kernel.

- Whole boots with four CPUs under QEMU: x86-64 238.9 s, ARM64 305.5 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`; every fuzz target for 1,000 runs; `tools/refused-connect-probe.py` and `tools/xhci-cancel-ack-probe.py`, fixed and `--old`.
- The analyser has nothing new to say on either architecture.

## Found by the checks

`process-user` failed once, with one CPU, on this branch: `init` connects without blocking to a
port where nothing listens, waits for the error, and wants the next `connect` to tell the same
refusal. But the refusal can be there before the first call returns. That call then tells it, and
the next one is a new attempt, which may still be under way (`EINPROGRESS`), as on Linux. The test
takes both now (TEST-39). `tools/refused-connect-probe.py` has the kernel wait in the first call:
with `--old` the test fails each time.

## Gaps

- No mouse has been tried on a real machine (DRV-37), and no tablet is driven.
- The keys that are no characters do nothing on the console, as before (DRV-36).
- A device has one driver: a keyboard with a disk in it is the disk's.
