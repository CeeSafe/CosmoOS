#!/usr/bin/env python3
"""Prove firmware_load does not open what is no regular file.

--old reverses the fix commit's firmware.cee: the name is opened before it
is looked at, a named pipe's open waits for a writer, and the self-test
firmware, which asks from a second thread and gives it two seconds, finds
the load still waiting (it then lets it go with a writer of its own).
"""
import sys
import fixprobe

sys.exit(fixprobe.run(
    "firmware-pipe-probe", __doc__,
    "Wi-Fi groundwork after review: an address for a link that comes while the interface is down",
    ["kernel/device/firmware.cee"],
    ["firmware"],
    [],
    ["a named pipe under a firmware's name was opened: the load waited for its writer"],
    []))
