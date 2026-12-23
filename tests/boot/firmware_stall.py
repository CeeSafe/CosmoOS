"""The firmware-handover stall and its one retry (docs/testing/flakes.md,
"firmware handover"; five sightings by 2026-10-11).

Now and then QEMU runs, OVMF clears the screen, and then nothing: no loader
banner, no kernel output, for the whole boot. The kernel never ran, so it
is not a kernel failure; but it fails whatever boot it lands in. The rule:

- A boot whose log shows our loader's banner (``cosmoboot-uefi``) within
  HANDOVER_S, or whose QEMU exits within it, has handed over: it is never
  retried, so a kernel that hangs or dies -- after printing anything at
  all -- still fails.
- One that shows neither is killed and started once more, and the result
  says "firmware stall, retried".
- A second stall fails the boot (FirmwareStall): twice in a row is not the
  sporadic stall this exists for.

The same stall follows a restart that the guest asks for, inside one QEMU
(backlog TEST-21): the kernel writes its last line and resets the machine,
the firmware clears the screen, and that is all. AfterRestart holds that to
the same rule. The kernel's last line starts the time, and a firmware that
printed nothing but escape sequences by its end is reset once more; nothing
of the guest has run since it asked, so its disk is as it left it. Any text
after that line ends the watch: the loader's banner, or whatever follows the
line where a test prints a log of an earlier boot. A second stall in the same
boot is left to the boot's deadline.

Shared by tests/boot/run_boot_test.py and the install_test.Boot boots
(test-install, test-busybox, test-net-login).
"""

import re
import time

BANNER = b"cosmoboot-uefi"
HANDOVER_S = 30.0
RETRIED_NOTE = "firmware stall, retried"
RESTART = b"reboot: restart through"   # the kernel's last line before it resets the machine, by any method
ESCAPES = re.compile(rb"\x1b\[[0-9;?=]*[A-Za-z]|\s")
RESTART_NOTE = "firmware stall after a restart, reset once more"


class FirmwareStall(Exception):
    pass


def handed_over(read_log, proc, deadline, clock=time.monotonic, sleep=time.sleep, poll_s=0.5):
    """True once `read_log()` holds the loader banner or `proc` has exited;
    False if neither happened by `deadline` (a `clock()` value). The last
    look is at the deadline itself, so a banner printed during the final
    sleep still counts."""
    while True:
        if proc.poll() is not None:
            return True   # it exited: whatever happened is in the log, not a stall
        if BANNER in read_log():
            return True
        now = clock()
        if now >= deadline:
            return False
        sleep(min(poll_s, deadline - now))


def launch_with_retry(launch, read_log, kill, on_retry, handover_s=HANDOVER_S, clock=time.monotonic,
                      sleep=time.sleep):
    """Start a boot with `launch(attempt)` (attempt 0, then 1), watching
    `read_log(attempt)`; a stalled first attempt is killed (`kill(proc)`),
    reported (`on_retry()`), and started once more. Returns (proc, retried).
    Raises FirmwareStall after a second stall, having killed it. A caller
    whose whole boot may take less than HANDOVER_S passes its own bound."""
    for attempt in (0, 1):
        proc = launch(attempt)
        if handed_over(lambda: read_log(attempt), proc, clock() + handover_s, clock=clock, sleep=sleep):
            return proc, attempt == 1
        kill(proc)
        if attempt == 0:
            on_retry()
    raise FirmwareStall(f"the firmware did not hand over within {handover_s:.0f}s, twice (no loader banner)")


class AfterRestart:
    """Watches one boot's log for the stall after a restart: look() is True
    once, when the machine is to be reset again."""

    def __init__(self, handover_s=HANDOVER_S):
        self.handover_s = handover_s
        self.at = -1        # where the last restart's line is in the log
        self.since = 0.0    # when it was first seen
        self.reset = False  # the one reset is spent

    def look(self, log, now):
        """`log` (bytes or bytearray) so far, `now` a clock's seconds."""
        at = log.rfind(RESTART)
        if at != self.at:
            self.at, self.since = at, now
        if at < 0 or self.reset or now - self.since < self.handover_s:
            return False
        _, _, after = bytes(log[at:]).partition(b"\n")
        if ESCAPES.sub(b"", after):
            return False
        self.reset = True
        return True
