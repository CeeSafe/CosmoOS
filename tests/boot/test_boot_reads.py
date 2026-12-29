#!/usr/bin/env python3
"""How the boot tests read their machine: checks of the harness itself, without
one (docs/audit/2026-12-29-steady-tests-report.md).

  - a program's line that the kernel's log cut in two is found, and one that is
    not there is still missed;
  - a port that is given to QEMU is one that the system gives to nobody;
  - a sound is as long as it was, wherever another one begins and ends beside it.
"""

import math
import os
import socket
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nettest  # noqa: E402
import sound_test  # noqa: E402
from install_test import Fail, mended, need  # noqa: E402

FAILURES = []
CHECKS = 0


def check(cond, what):
    global CHECKS
    CHECKS += 1
    print(f"{'ok  ' if cond else 'FAIL'} {what}")
    if not cond:
        FAILURES.append(what)


def found(text, pattern):
    try:
        return need(text, pattern, "x") is not None
    except Fail:
        return False


# --- lines (main at 9c245b54, 2026-12-28: test-snapshot and test-upgrade on x86-64) ---
INSTALL = """cosmo-install vdc
[ INFO] process: pid 131 'cosmo-install' created, entry 0x000055e9849ba190, 3 segments
cosmo-install: vdc already has[ INFO] net: eth0: fec0::5054:ff:fec0:5f05/64 from a router's advertisement
 a partition table; --force replaces it
[ INFO] process: pid 131 'cosmo-install' exited with status 3 (80 syscalls)
cosmo$ """
UPGRADE = """[ INFO] process: pid 19 'ls' exited with status 1 (25 syscalls)
0[ INFO] process: pid 21 'netcfg' created, entry 0x0000000000400190, 3 segments

[ INFO] process: pid 20 'grep' exited with status 1 (30 syscalls)
s7-kept-143401-1798497548
"""


def lines():
    check(found(INSTALL, r"already has a partition table; --force replaces it"), "a line cut in its middle is found")
    check(found(UPGRADE, r"^0$"), "a line cut before its end is found")
    check(not found(UPGRADE, r"^1$"), "a line that is not there is not found")
    check(not found("10[ INFO] a: b\n\n", r"^0$"), "a line that is another is not found")
    check(found("ab[ INFO] x: 1\n[ WARN] y: 2\ncd[DEBUG] z: 3\nef\n", r"^abcdef$"), "a line cut twice, by three lines")
    plain = "one\n[ INFO] two\nthree\n[ERROR] four\n"
    check(mended(plain) == plain, "a text with no line cut stays as it is")
    check(sorted(mended(INSTALL).split("\n")) == sorted(
        INSTALL.replace("has[ INFO]", "has a partition table; --force replaces it\n[ INFO]", 1)
        .replace("\n a partition table; --force replaces it", "", 1).split("\n")), "nothing is lost and nothing added")
    check(mended("ab[ INFO] x: 1") == "ab\n[ INFO] x: 1", "a line whose rest never came")


# --- ports ---
def ports():
    given = [nettest.free_port() for _ in range(200)]
    check(len(set(given)) == 200, "no port is given twice")
    low = 49152
    if os.path.exists("/proc/sys/net/ipv4/ip_local_port_range"):
        low = int(open("/proc/sys/net/ipv4/ip_local_port_range").read().split()[0])
    check(max(given) < low, f"every port is below the {low} from which the system gives them out")
    old = nettest.PORTS
    nettest._given.clear()
    with socket.socket() as t, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
        t.bind(("127.0.0.1", 0))   # held here for the whole check, whatever else this computer runs
        u.bind(("127.0.0.1", 0))
        nettest.PORTS = [t.getsockname()[1], u.getsockname()[1], given[-1]]
        check(nettest.free_port() == given[-1], "a port that somebody has, for TCP or for UDP, is not given")
        try:
            nettest.free_port()
            check(False, "with none left, that is said")
        except OSError as e:
            check("no free port" in str(e), "with none left, that is said")
    nettest.PORTS = old


# --- sounds ---
def sounds():
    """One second of 900 Hz on the left with half a second of 1300 Hz on the right, which begins anywhere in a piece and
    comes as the card gives it: made for another rate, so that each edge is a little less than clean."""
    tones = (500, 700, 900, 1200, 1300, 1500, 1750, 2000, 2500, 3000)
    wrong, short = [], 0
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "heard.wav")
        for lead in (0, 320, 640):
            for off in range(9600, 10560, 80):
                def s(f, i, a=sound_test.LOUD):
                    return int(a * math.sin(2 * math.pi * f * i / 48000))
                left = [s(700, i) for i in range(4800 + lead)] + [s(900, i) for i in range(48000)]
                right = left[:4800 + lead] + [0] * 48000
                for i in range(24000):   # an edge of a third of a piece, as a mixer's ramp leaves it
                    ramp = min(1.0, (i + 1) / 320, (24000 - i) / 320)
                    right[4800 + lead + off + i] = int(s(1300, i) * ramp)
                end = [s(1500, i) for i in range(4800)]
                with open(path, "wb") as f:
                    f.write(b"data\0\0\0\0" + b"".join(struct.pack("<hh", a, b) for a, b in zip(left + end, right + end)))
                pieces = sound_test.hear(path, tones)
                whole = sound_test.on_left(pieces, 900)
                if len(whole) != 1 or abs(whole[0][2] / 50 - 1.0) > 0.045:
                    wrong.append((lead, off, whole))
                short += sum(r[2] for r in sound_test.runs(pieces) if r[0] == 900) < whole[0][2]
        check(not wrong, f"the first sound is a second long wherever the second begins {wrong[:1]}")
        check(short > 0, f"the sum of its three parts is less than that at {short} of the 36 places")
    gap = [((900, 12000), (0, 0))] * 20 + [((0, 0), (0, 0))] + [((900, 12000), (0, 0))] * 29
    check(len(sound_test.on_left(gap, 900)) == 2, "a gap of one piece makes two of it")


lines()
ports()
sounds()
print(f"test_boot_reads: {CHECKS - len(FAILURES)} of {CHECKS} checks passed")
sys.exit(1 if FAILURES else 0)
