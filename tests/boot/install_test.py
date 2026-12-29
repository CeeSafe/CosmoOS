#!/usr/bin/env python3
"""Roadmap M2's acceptance test: install to a blank disk, reboot from it,
write a file, reboot, read it (docs/userland/testing.md, "test-install");
and, since roadmap M6, install a package from the repository the
installer put on the disk.

    install_test.py --image cosmoos.img --workdir DIR [--stages install,...]

Stages: `install`, then `alongside` (see stage_alongside), then `reboot` (boot the installed disk alone -- no
other disk attached -- check init switched to it, write /persist.txt,
power off; boot it again, read the file back and `pkg install hello`), then `usb` (the same disk, and the live image, on
USB behind a hub: the root is waited for), then `fallback` (a
live image whose command line names the blank scratch disk as root=, and
re-signed with the build's key since the command line is signed: init says
it cannot mount it and the live shell works).

Stage `install`: boot the live image with a blank 256 MiB virtio disk
attached, find that disk in `cosmo-install --list` by its size, install on
it, check that a second install without --force is refused, mount the new
root and look at it, and power off. Then, on the host, read the disk
image: a valid GPT, partition 1 the boot image's ESP byte for byte (its
signed command line says root=boot-disk; roadmap M5), and partition 2 of
the CosmoOS root type.

Each boot is QEMU through scripts/qemu-run.sh with the serial console on
stdin/stdout; commands are typed at the shell's prompt as the shell test
does (tests/boot/shelltest.py). Every boot's serial log is kept in the
work directory. Exit 0 PASS, 1 FAIL.
"""

import argparse
import os
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import uuid
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import firmware_stall  # noqa: E402
import stall_diag  # noqa: E402
import mkmanifest  # noqa: E402
import modsign  # noqa: E402

PROMPT = b"\ncosmo$ "

# Roadmap 1.2 B5: with COSMO_TEST_ENCRYPT set to a passphrase, a test that
# boots through Boot runs on an encrypted root unchanged -- every
# `cosmo-install` it types gets --encrypt, and the passphrase is typed at
# each prompt the installer and init's unlock print (test-encrypt's last
# stage runs the B1-B4 tests this way).
ENCRYPT_PASS = os.environ.get("COSMO_TEST_ENCRYPT", "")
ENCRYPT_PROMPTS = (b"new passphrase: ", b"new passphrase again: ", b"passphrase for cosmo-root: ")

# An installed system's console logs in (docs/userland/design.md, "The
# console's session"): at its first boot it asks for root's password, then
# at every boot for the login. Boot answers each prompt as a person would,
# with this password, so every test of an installed system logs in. It is
# made for the run, and kept in the environment so that a test this one
# starts logs in to the same disks.
LOGIN_PASS = os.environ.setdefault("COSMO_TEST_LOGIN", "cosmo-" + secrets.token_hex(6))
LOGIN_ANSWERS = ((b"New password: ", LOGIN_PASS), (b"Retype password: ", LOGIN_PASS), (b" login: ", "root"),
                 (b"\nPassword: ", LOGIN_PASS))


# The format a fresh install is at, and the one a first snapshot leaves:
# an encrypted root is made at 14, which a snapshot does not raise.
FORMAT_FRESH = 14 if ENCRYPT_PASS else 11
FORMAT_SNAP = 14 if ENCRYPT_PASS else 12


def encrypted_cmd(cmd):
    """`cmd` with --encrypt after each cosmo-install that installs."""
    if not ENCRYPT_PASS:
        return cmd
    return re.sub(r"\bcosmo-install (?!--list)", "cosmo-install --encrypt ", cmd)
TARGET_MIB = 256
SS = 512
EXIT_SUCCESS = (0x10 << 1) | 1
EXIT_FAILURE = (0x11 << 1) | 1
ESP_TYPE = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
ROOT_TYPE = uuid.UUID("c9b09224-e00d-418e-846a-9f1d9a61bfd5")


class Fail(Exception):
    pass


class Boot:
    """One QEMU boot: the serial log accumulates in memory and on disk."""

    def __init__(self, name, image, workdir, env_extra, timeout):
        self.name = name
        self.log_path = os.path.join(workdir, f"boot-{name}.log")
        self.lock = threading.Lock()
        self.prompts_seen = 0
        self.logged_in = False   # a login prompt was answered: `exit` would log out, not end the boot
        self.auto_answer = True  # the reader answers the prompts (answers() pauses it)
        # Seconds each command typed may take, when a boot's length is the
        # sum of its commands rather than a property (per_command below).
        self.command_budget = None
        env = dict(os.environ)
        env.update(env_extra)
        base = os.path.splitext(self.log_path)[0]
        # Evidence for a boot that misses its deadline (stall_diag.py): QEMU's
        # trace of the virtio-rng device beside the log, and a QMP socket to
        # ask QEMU what the CPUs were doing before the boot is killed. A test
        # that has a QMP socket of its own keeps it; this one's path is short,
        # as a socket's must be.
        env.setdefault("QEMU_TRACE_LOG", base + "-trace.log")
        if not env.get("QEMU_QMP"):
            env["QEMU_QMP"] = os.path.join(tempfile.mkdtemp(prefix="cq"), "qmp")
        self.qmp_path = env["QEMU_QMP"]
        self.diag_path = base + "-diag.log"

        # A boot whose firmware never hands over is killed and started once
        # more; the first attempt's log is kept beside the second
        # (tests/boot/firmware_stall.py).
        def launch(attempt):
            if attempt:
                os.replace(self.log_path, os.path.splitext(self.log_path)[0] + "-stall.log")
                if os.path.exists(env["QEMU_TRACE_LOG"]):
                    os.replace(env["QEMU_TRACE_LOG"], os.path.splitext(self.log_path)[0] + "-stall-trace.log")
            # Each attempt's reader appends to that attempt's own buffer.
            self.buf = bytearray()
            self.answered = 0   # where the last prompt answered (a passphrase, a password, the login) ends
            self.deadline = time.monotonic() + timeout
            self.t0 = time.monotonic()
            # QEMU's own messages go to a file of their own: one printed
            # inside a guest line (a hot unplug's `wrong value for
            # queue_enable`) split that line in the serial text. The first
            # attempt starts the file afresh; a retry adds to it.
            with open(os.path.splitext(self.log_path)[0] + "-qemu.log", "ab" if attempt else "wb") as qerr:
                self.proc = subprocess.Popen([os.path.join(ROOT, "scripts", "qemu-run.sh"), image],
                                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=qerr, env=env)
            self.log = open(self.log_path, "wb")
            # Each line again with the second it arrived at, from launch:
            # a deadline missed says whether the boot was slow throughout
            # or stopped at one command.
            self.times = open(os.path.splitext(self.log_path)[0] + "-times.log", "wb")
            self.last_line_s = 0.0
            self.reader = threading.Thread(target=self._read, args=(self.proc, self.log, self.buf), daemon=True)
            self.reader.start()
            return self.proc

        def read_log(attempt):
            with self.lock:
                return bytes(self.buf)

        def kill(proc):
            proc.kill()
            proc.wait()
            # qemu-run.sh execs QEMU: its exit closes the pipe, so the
            # reader ends; wait for it before the log closes.
            self.reader.join()
            self.log.close()

        def on_retry():
            print(f"{name}: {firmware_stall.RETRIED_NOTE} (no loader banner within "
                  f"{firmware_stall.HANDOVER_S:.0f}s)", flush=True)

        try:
            _, self.stall_retried = firmware_stall.launch_with_retry(
                launch, read_log, kill, on_retry, handover_s=min(firmware_stall.HANDOVER_S, timeout))
        except firmware_stall.FirmwareStall as e:
            raise Fail(f"{name}: {e}")
        threading.Thread(target=self._watch_restarts, args=(self.proc, base + "-restart-stall.log"), daemon=True).start()

    def _watch_restarts(self, proc, diag_path, handover_s=firmware_stall.HANDOVER_S, poll_s=1.0):
        """A firmware that stalls after a restart the guest asked for is
        reset once more (tests/boot/firmware_stall.py), whatever the test is
        waiting for; the time it took is given back to the deadline, and
        what the CPUs were doing is written down first."""
        watch = firmware_stall.AfterRestart(handover_s)
        while proc.poll() is None:
            with self.lock:
                stalled = watch.look(self.buf, time.monotonic())
            if stalled:
                stall_diag.capture(self.qmp_path, diag_path)
                self.deadline += time.monotonic() - watch.since
                done = stall_diag.reset(self.qmp_path)
                print(f"{self.name}: {firmware_stall.RESTART_NOTE if done else 'firmware stall after a restart'} "
                      f"(no loader banner within {handover_s:.0f}s; CPUs at {' '.join(stall_diag.where(diag_path))}; "
                      f"{diag_path})", flush=True)
                return
            time.sleep(poll_s)

    def _read(self, proc, log, buf):
        partial = b""
        times = self.times
        while True:
            b = proc.stdout.read1(4096) if hasattr(proc.stdout, "read1") else proc.stdout.read(1)
            if not b:
                break
            with self.lock:
                buf += b
            log.write(b)
            log.flush()
            *lines, partial = (partial + b).split(b"\n")
            if lines:
                self.last_line_s = time.monotonic() - self.t0
                times.write(b"".join(b"%8.2f %s\n" % (self.last_line_s, ln.rstrip(b"\r")) for ln in lines))
                times.flush()
            answers = LOGIN_ANSWERS + (tuple((p, ENCRYPT_PASS) for p in ENCRYPT_PROMPTS) if ENCRYPT_PASS else ())
            while True:
                with self.lock:
                    if not self.auto_answer:
                        break
                    hits = [(buf.find(p, self.answered), p, a) for p, a in answers]
                    hits = [h for h in hits if h[0] >= 0]
                    if not hits:
                        break
                    i, p, a = min(hits)
                    self.answered = i + len(p)
                if p == b" login: ":
                    self.logged_in = True
                elif p in (b"New password: ", b"Retype password: ", b"\nPassword: "):
                    # As a person types it: after the prompt, which BusyBox
                    # prints before it turns echo off (bb_ask_noecho).
                    time.sleep(0.5)
                try:
                    proc.stdin.write(a.encode() + b"\n")
                    proc.stdin.flush()
                except (BrokenPipeError, ValueError):
                    return

    def answers(self, on):
        """Pause or resume the reader's answers to the prompts: a test that
        types at the login itself pauses them. Resumed, the reader answers
        the prompts that come from then on."""
        with self.lock:
            self.auto_answer = on
            self.answered = len(self.buf)

    def mark(self):
        with self.lock:
            return len(self.buf)

    def type(self, line):
        self.proc.stdin.write(line.encode() + b"\n")
        self.proc.stdin.flush()

    def wait_text(self, needle, start, what):
        """Wait for `needle` in the log from offset `start`; return the
        offset after it."""
        while time.monotonic() < self.deadline:
            with self.lock:
                i = self.buf.find(needle, start)
            if i >= 0:
                return i + len(needle)
            if self.proc.poll() is not None:
                raise self.qemu_gone(what)
            time.sleep(0.1)
        raise self.late(f"{needle!r} for {what}")

    def qemu_gone(self, what):
        """The failure for a QEMU that ended by itself, with the last of what it said: an assertion of its own is
        only there, and a CI run's other files are hard to come by."""
        said = []
        if getattr(self, "log_path", None):   # a Boot built without __init__ (test_boot_deadline.py) has none
            with open(os.path.splitext(self.log_path)[0] + "-qemu.log", "rb") as f:
                said = f.read().decode("utf-8", errors="replace").splitlines()
        return Fail(f"{self.name}: QEMU exited (code {self.proc.returncode}) waiting for {what}"
                    + "".join(f"\n  QEMU: {line}" for line in said[-10:]))

    def late(self, what, more=""):
        """The failure for something that did not come in time, with the system's last lines and QEMU's word on where
        its processors stand: a CI run's other files are hard to come by."""
        said = self.text().splitlines()[-20:]
        if getattr(self, "qmp_path", None):   # a Boot built without __init__ (test_boot_deadline.py) has none
            stall_diag.capture(self.qmp_path, self.diag_path)
            said.append(f"CPUs at {' '.join(stall_diag.where(self.diag_path))}")
        return Fail(f"{self.name}: no {what} before the deadline{more}" + "".join(f"\n  | {line}" for line in said))

    def text(self):
        with self.lock:
            return self.buf.decode("utf-8", "replace").replace("\r", "")

    def wait_prompt(self, what):
        """Wait for the next prompt after the ones already consumed."""
        while time.monotonic() < self.deadline:
            with self.lock:
                n = self.buf.count(PROMPT)
            if n > self.prompts_seen:
                self.prompts_seen = n
                return
            if self.proc.poll() is not None:
                raise self.qemu_gone(what)
            time.sleep(0.1)
        raise self.late(f"prompt after {what}", f" ({time.monotonic() - self.t0:.0f} s from launch; the last line at "
                                                f"{self.last_line_s:.1f} s)")

    def per_command(self, seconds):
        """From now on each command has `seconds` of its own to answer in,
        beyond the boot's deadline if it must: for a boot that is a long
        run of commands, where what the deadline guards against -- one that
        never answers -- is a property of each command, and the total is
        the runner's speed times their number (be_test.py's be-space)."""
        self.command_budget = seconds

    def run(self, cmd):
        """Type `cmd`, wait for the next prompt, return what it printed."""
        cmd = encrypted_cmd(cmd)
        if self.command_budget is not None:
            self.deadline = max(self.deadline, time.monotonic() + self.command_budget)
        before = len(self.text())
        self.proc.stdin.write(cmd.encode() + b"\n")
        self.proc.stdin.flush()
        self.wait_prompt(repr(cmd))
        out = self.text()[before:]
        return out

    def status(self, cmd, tag):
        """Run `cmd`, then report its exit status as `tag=N` on a line of
        its own: this shell expands `$?` for a whole line before running
        any of it, so `cmd; echo $?` would report the line before."""
        out = self.run(cmd)
        return out + self.run(f"echo {tag}=$?")

    def finish(self, cmd="exit"):
        """Type `cmd` (ending init), wait for QEMU to exit, return its code.
        After a login, `exit` logs out to the login screen: SIGUSR2 to init
        ends the boot as `exit` from the console shell did (BusyBox's
        `poweroff` sends it, but a test may have rolled the base system back
        to a release without that applet; `kill` is the shell's own)."""
        if cmd == "exit" and self.logged_in:
            cmd = "kill -USR2 1"
        if self.command_budget is not None:
            self.deadline = max(self.deadline, time.monotonic() + self.command_budget)
        self.proc.stdin.write(cmd.encode() + b"\n")
        self.proc.stdin.flush()
        try:
            rc = self.proc.wait(timeout=max(1.0, self.deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            self.proc.kill()
            raise Fail(f"{self.name}: QEMU did not exit after {cmd!r}")
        self.reader.join(timeout=5)
        self.log.close()
        if rc == EXIT_FAILURE:
            # The kernel's own word for a panic or an init that failed. A CI run's log files are hard to come by.
            print(f"{self.name}: the system ended with a failure after {cmd!r}; its last lines:")
            print("".join(f"  | {line}\n" for line in self.text().splitlines()[-40:]), end="", flush=True)
        return rc

    def kill(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        try:
            self.log.close()
        except Exception:
            pass

    def elapsed(self):
        return time.monotonic() - self.t0


LOG_LINE = re.compile(r"\[(?: INFO| WARN|ERROR|DEBUG)\] ")


def mended(text):
    """The console's text with each line whole that a line of the kernel's log cut in two. A program writes a line in
    several pieces when it likes; the kernel's line falls between two of them, from another CPU, and the rest of the
    program's line comes after it, or after several. Here the program's line stands whole before them."""
    out, held, log = [], None, []
    for line in text.split("\n"):
        m = LOG_LINE.search(line)
        if held is None:
            if m is None or m.start() == 0:
                out.append(line)
            else:
                held, log = line[:m.start()], [line[m.start():]]
        elif m is not None and m.start() == 0:
            log.append(line)
        elif m is not None:   # the rest was cut again
            held += line[:m.start()]
            log.append(line[m.start():])
        else:
            out += [held + line, *log]
            held = None
    return "\n".join(out + ([held, *log] if held is not None else []))


def need(text, pattern, what):
    """The match of `pattern`, in the text as it came or with the lines whole that the kernel's log cut; without one,
    the failure shows what there was: a CI run's other files are hard to come by, and a line can be missing, be
    another, or have something in front of it."""
    m = re.search(pattern, text, re.M) or re.search(pattern, mended(text), re.M)
    if not m:
        raise Fail(f"{what}: no line matching {pattern!r} in" + "".join(f"\n  | {ln}" for ln in text.splitlines()[-150:]))
    return m


FREE_WARNING = r"cosmofs: free block count \d+ differs from the superblock's \d+"


def no_free_warning(text, what):
    """Roadmap 1.1 P3: a cleanly unmounted cosmofs mounts with its
    superblock's free count matching its bitmap."""
    m = re.search(FREE_WARNING + r".*$", text, re.M)
    if m:
        raise Fail(f"{what}: the mount warned '{m.group(0)}'")


# --- reading a GPT on the host ----------------------------------------------------

def parse_gpt(data):
    """(disk GUID, [(index, type, unique, first, last)]) of a valid table, or raise."""
    n = len(data) // SS
    if data[510:512] != b"\x55\xaa" or data[446 + 4] != 0xEE:
        raise Fail("target: no protective MBR")
    tables = []
    for lba in (1, n - 1):
        h = bytearray(data[lba * SS:lba * SS + 92])
        if h[:8] != b"EFI PART":
            raise Fail(f"target: no GPT header at LBA {lba}")
        crc = int.from_bytes(h[16:20], "little")
        h[16:20] = b"\0\0\0\0"
        if zlib.crc32(bytes(h)) & 0xFFFFFFFF != crc:
            raise Fail(f"target: GPT header CRC at LBA {lba}")
        my = int.from_bytes(h[24:32], "little")
        entries_lba = int.from_bytes(h[72:80], "little")
        count = int.from_bytes(h[80:84], "little")
        size = int.from_bytes(h[84:88], "little")
        ecrc = int.from_bytes(h[88:92], "little")
        arr = data[entries_lba * SS:entries_lba * SS + count * size]
        if my != lba or zlib.crc32(arr) & 0xFFFFFFFF != ecrc:
            raise Fail(f"target: GPT entries at LBA {lba} do not match their header")
        parts = []
        for i in range(count):
            e = arr[i * size:(i + 1) * size]
            if e[:16] == bytes(16):
                continue
            parts.append((i + 1, uuid.UUID(bytes_le=bytes(e[:16])), uuid.UUID(bytes_le=bytes(e[16:32])),
                          int.from_bytes(e[32:40], "little"), int.from_bytes(e[40:48], "little")))
        tables.append((bytes(h[56:72]), parts))
    if tables[0] != tables[1]:
        raise Fail("target: primary and backup GPT disagree")
    return tables[0]


def esp_of(image_bytes):
    """Partition 1's bytes of a GPT disk image."""
    _, parts = parse_gpt(image_bytes)
    for idx, typ, _, first, last in parts:
        if idx == 1 and typ == ESP_TYPE:
            return image_bytes[first * SS:(last + 1) * SS]
    raise Fail("boot image: no ESP as partition 1")


# --- a disk laid out as Windows lays one out, on the host -----------------------------

ALONG_MIB = 512
MIB_S = (1 << 20) // SS
WIN_PARTS = [   # (type, first MiB, last MiB or None for the last usable sector, name)
    (ESP_TYPE, 1, 17, "EFI system partition"),
    (uuid.UUID("e3c9e316-0b5c-4db8-817d-f92df00215ae"), 17, 33, "Microsoft reserved partition"),
    (uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"), 33, 491, "Basic data partition"),
    (uuid.UUID("de94bba4-06d1-4d40-a16a-bfd50179d6ac"), 491, None, ""),
]


def windows_disk(path, seed):
    """A GPT disk of ALONG_MIB with WIN_PARTS (named, the recovery partition
    required as Windows marks it), no free stretch, every partition full of
    seeded bytes (the ESP no file system: firmware boots past it) but the
    data partition, which ntfs_volume then makes NTFS. The table's
    entries' bytes."""
    n = ALONG_MIB * MIB_S
    data = bytearray(random_bytes(seed, ALONG_MIB << 20))
    last_usable = n - 34
    ents = bytearray(128 * 128)
    for i, (typ, f, l, name) in enumerate(WIN_PARTS):
        e = bytearray(128)
        e[0:16] = typ.bytes_le
        e[16:32] = uuid.UUID(int=(0x5eed << 96) + i).bytes_le
        e[32:40] = (f * MIB_S).to_bytes(8, "little")
        e[40:48] = ((l * MIB_S - 1) if l else last_usable).to_bytes(8, "little")
        if i == 3:
            e[48:56] = (1 | (1 << 63)).to_bytes(8, "little")
        e[56:56 + 2 * len(name)] = name.encode("utf-16-le")
        ents[i * 128:(i + 1) * 128] = e
    data[0:SS] = bytes(SS)
    mbr = bytearray(SS)
    mbr[446:462] = bytes([0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF]) + (1).to_bytes(4, "little") + \
        min(n - 1, 0xFFFFFFFF).to_bytes(4, "little")
    mbr[510:512] = b"\x55\xaa"
    data[0:SS] = mbr
    disk_guid = uuid.UUID(int=0xd15c).bytes_le
    for my, alt, elba in ((1, n - 1, 2), (n - 1, 1, n - 33)):
        h = bytearray(SS)
        h[0:8] = b"EFI PART"
        h[8:12] = (0x10000).to_bytes(4, "little")
        h[12:16] = (92).to_bytes(4, "little")
        h[24:32] = my.to_bytes(8, "little")
        h[32:40] = alt.to_bytes(8, "little")
        h[40:48] = (34).to_bytes(8, "little")
        h[48:56] = last_usable.to_bytes(8, "little")
        h[56:72] = disk_guid
        h[72:80] = elba.to_bytes(8, "little")
        h[80:84] = (128).to_bytes(4, "little")
        h[84:88] = (128).to_bytes(4, "little")
        h[88:92] = (zlib.crc32(bytes(ents)) & 0xFFFFFFFF).to_bytes(4, "little")
        h[16:20] = (zlib.crc32(bytes(h[:92])) & 0xFFFFFFFF).to_bytes(4, "little")
        data[my * SS:(my + 1) * SS] = h
        data[elba * SS:(elba + 32) * SS] = ents
    with open(path, "wb") as fh:
        fh.write(data)
    return bytes(ents)


NTFS_TOOLS = ("mkntfs", "ntfscp", "ntfscat", "ntfsresize")


def firmware_vars(path):
    """A fresh firmware variable store at `path`, for QEMU_VARS (scripts/
    qemu-run.sh): on x86 the VARS template beside the firmware's code
    image, on AArch64 64 MiB of zeros, which the firmware formats."""
    arch = os.environ.get("QEMU_ARCH", "x86_64")
    if arch == "aarch64":
        with open(path, "wb") as f:
            f.truncate(64 << 20)
        return
    code = subprocess.run([os.path.join(ROOT, "scripts", "find-firmware.sh"), arch], capture_output=True,
                          text=True).stdout.strip()
    d, name = os.path.split(code)
    for vars_name in (name.replace("CODE", "VARS"), name.replace("x86_64-code", "i386-vars"),
                      name.replace("code", "vars")):
        if vars_name != name and os.path.isfile(os.path.join(d, vars_name)):
            shutil.copyfile(os.path.join(d, vars_name), path)
            return
    raise Fail(f"alongside: no variable store template beside {code}")


def ntfs_volume(disk, work, first_mib, last_mib, payload):
    """The data partition (first_mib to last_mib of `disk`) made NTFS by
    mkntfs, as Windows' partition would be, with `payload` as /big.bin."""
    vol = os.path.join(work, "ntfs.img")
    with open(vol, "wb") as f:
        f.truncate((last_mib - first_mib) << 20)
    src = os.path.join(work, "big.bin")
    with open(src, "wb") as f:
        f.write(payload)
    for cmd in (["mkntfs", "-F", "-f", "-q", "-s", str(SS), "-c", "4096", "-L", "win", vol],
                ["ntfscp", "-f", vol, src, "/big.bin"]):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            raise Fail(f"alongside: {' '.join(cmd)}: {r.stdout}{r.stderr}")
    data = open(vol, "rb").read()
    with open(disk, "r+b") as f:
        f.seek(first_mib << 20)
        f.write(data)


def random_bytes(seed, n):
    out = bytearray()
    block = 0
    while len(out) < n:
        out += zlib.compress(seed + block.to_bytes(8, "little"), 0)[-64:] * 1024
        block += 1
    return bytes(out[:n])


# --- stages -----------------------------------------------------------------------

def stage_install(args, results):
    work = args.workdir
    live = os.path.join(work, "live")
    os.makedirs(live, exist_ok=True)
    image = os.path.join(live, "cosmoos.img")
    shutil.copyfile(args.image, image)   # the scratch disks qemu-run.sh makes land beside it
    target = os.path.join(work, "target.img")
    with open(target, "wb") as f:
        f.truncate(TARGET_MIB << 20)
    env = {
        "QEMU_EXTRA": (os.environ.get("QEMU_EXTRA", "") +
                       f" -drive if=none,id=inst,format=raw,file={target} -device virtio-blk-pci,drive=inst").strip(),
    }
    b = Boot("install", image, work, env, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        out = b.run("cosmo-install --list")
        m = need(out, rf"^(\S+)\s+-\s+{(TARGET_MIB << 20) // SS}\s+{SS}\s", "cosmo-install --list")
        dev = m.group(1)
        t0 = time.monotonic()
        out = b.status(f"cosmo-install {dev}", "install-status")
        install_s = time.monotonic() - t0
        need(out, r"^install-status=0$", "cosmo-install")
        m = need(out, rf"^cosmo-install: installed on {dev}: esp ({dev}p?1), root ({dev}p?2), "
                      r"partuuid ([0-9a-f-]{36})$", "cosmo-install")
        root_dev, partuuid = m.group(2), m.group(3)
        out = b.status(f"cosmo-install {dev}", "again-status")
        need(out, r"^again-status=3$", "a second install without --force")
        need(out, r"already has a partition table; --force replaces it", "a second install without --force")
        # An encrypted root's key went with the installer's unmount: it is
        # unlocked again, as init would, before it is mounted to look at.
        unlock = f"cosmo-key unlock {root_dev} && " if ENCRYPT_PASS else ""
        out = b.run(f"{unlock}mkdir /mnt/v && mount -t cosmofs /dev/{root_dev} /mnt/v && ls -1 /mnt/v/sbin && ls -1 /mnt/v && "
                    "cat /mnt/v/etc/rc && cat /mnt/v/etc/pkg/repos.conf && ls -1 /mnt/v/var/lib/pkg/repo")
        out += b.status(f"cosmo-install --force {dev}", "busy-status")
        out += b.run("umount /mnt/v && echo look-ok")
        need(out, r"^busy-status=3$", "an install over a mounted disk")
        need(out, rf"^cosmo-install: {dev} is mounted$", "an install over a mounted disk")
        need(out, r"^look-ok$", "the installed root")
        # The installed disk's first mount after cosmo-install unmounted it.
        mnt = b.text()
        mnt = mnt[mnt.index("mount -t cosmofs /dev/"):]
        need(mnt, rf"vfs: mounted cosmofs on /mnt/v from {re.escape(root_dev)}$", "the installed root's first mount")
        no_free_warning(mnt[:mnt.index("vfs: mounted cosmofs on /mnt/v")], "the installed root's first mount")
        # Shell completeness S6: mkfs.cosmofs refuses the installed disk,
        # which has partitions -- the host check below finds the GPT and
        # the ESP intact.
        mk = b.status(f"mkfs.cosmofs /dev/{dev}", "mkfs-status")
        need(mk, r"^mkfs-status=1$", "mkfs.cosmofs on a disk with partitions")
        need(mk, rf"^mkfs\.cosmofs: {dev} has partitions \({dev}p?1, \.\.\.\): format one of them$",
             "mkfs.cosmofs on a disk with partitions")
        need(out, r"^cosmo-install$", "the installed /sbin")
        need(out, r"^svc boot$", "the installed /etc/rc")
        # Roadmap M6: the repository is on the root and repos.conf names it,
        # then (1.1 P6) the project's network repository.
        need(out, r"^local file:///var/lib/pkg/repo$", "the installed /etc/pkg/repos.conf (the disk's repository)")
        need(out, r"^cosmoos https://ceesafe\.github\.io/CosmoOS/repo/(x86_64|aarch64)$",
             "the installed /etc/pkg/repos.conf (the network repository)")
        need(out, r"^INDEX$", "the installed repository /var/lib/pkg/repo")
        for d in ("bin", "sbin", "etc", "dev", "proc", "tmp", "mnt", "var"):
            need(out, rf"^{d}$", f"the installed root's /{d}")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"install boot: QEMU exit code {rc}, expected {EXIT_SUCCESS}")
    except Exception:
        b.kill()
        raise
    results.append(f"install: PASS in {b.elapsed():.1f}s (cosmo-install {install_s:.1f}s on {dev}, "
                   f"root {root_dev} partuuid {partuuid})")

    # The disk, read on the host.
    data = open(target, "rb").read()
    _, parts = parse_gpt(data)
    if len(parts) != 2:
        raise Fail(f"target: {len(parts)} partitions, expected 2")
    (i1, t1, u1, f1, l1), (i2, t2, u2, f2, l2) = parts
    if (i1, t1, i2, t2) != (1, ESP_TYPE, 2, ROOT_TYPE):
        raise Fail(f"target: partitions {parts}")
    if str(u2) != partuuid:
        raise Fail(f"target: partition 2 is {u2}, the installer said {partuuid}")
    # The ESP as the live disk holds it after its boot: x86 firmware with
    # no variable store writes \NvVars into the ESP it booted from, before
    # the installer ever runs, and the installer copies what is there.
    esp_live = esp_of(open(image, "rb").read())
    esp_new = data[f1 * SS:(l1 + 1) * SS]
    if len(esp_new) != len(esp_live):
        raise Fail("target: partition 1 is not the size of the boot ESP")
    diff = [s for s in range(0, len(esp_live), SS) if esp_live[s:s + SS] != esp_new[s:s + SS]]
    if diff:
        raise Fail(f"target: partition 1 differs from the boot ESP in {len(diff)} sectors, expected none")
    results.append(f"install: target disk: GPT valid, ESP = boot ESP byte for byte, root partuuid {partuuid}, "
                   f"root partition sectors {f2}-{l2}")
    return {"target": target, "partuuid": partuuid}


def stage_login_guard(b):
    """The login guards the shell (U17), typed by hand with the reader's
    answers paused: a logout brings the login screen back, a wrong password
    is refused and the login asked again, and no shell prompt comes until
    the right one."""
    b.answers(False)
    try:
        at = b.mark()
        b.type("exit")
        at = b.wait_text(b" login: ", at, "the login screen after a logout")
        b.type("root")
        at = b.wait_text(b"\nPassword: ", at, "the password prompt")
        time.sleep(0.5)   # after the prompt, when echo is off (Boot._read)
        b.type(LOGIN_PASS + "-wrong")
        at = b.wait_text(b"Login incorrect", at, "a wrong password refused")
        at = b.wait_text(b" login: ", at, "the login asked again after a wrong password")
        with b.lock:
            prompts = b.buf.count(PROMPT)
        if prompts != b.prompts_seen:
            raise Fail("a shell prompt after a logout and a wrong password: the login did not guard the shell")
        b.type("root")
        b.wait_text(b"\nPassword: ", at, "the password prompt")
        time.sleep(0.5)
        b.type(LOGIN_PASS)
        b.wait_prompt("the login with root's password")
    finally:
        b.answers(True)


def stage_alongside(args, results):
    """Installing beside Windows on a disk with no free space: on a disk laid
    out as Windows lays one out (windows_disk), its data partition NTFS
    (ntfs_volume), `cosmo-install --free` is refused and names cosmo-shrink;
    `cosmo-shrink --check` says what the volume can give; --size below that
    is refused; `cosmo-shrink --size 300M` shrinks it; --list shows the free
    stretch; --free adds the ESP and the root in it. On the host: the table's
    entries as they were but partition 3's end, the ESP, reserved and
    recovery partitions unchanged, the shrunk volume consistent to
    ntfsresize --check and /big.bin read back by ntfscat, the new ESP the
    boot ESP. Then the disk boots alone into its new root, past the foreign
    ESP. The stage's boots share a firmware variable store: the live
    system started again with the disk attached gives the new ESP a boot
    entry (backlog BOOT-12), and the disk alone starts from that entry.
    Needs ntfs-3g's tools (ci/Dockerfile installs them)."""
    missing = [t for t in NTFS_TOOLS if shutil.which(t) is None]
    if missing:
        raise Fail(f"alongside: {', '.join(missing)} not installed (ntfs-3g)")
    work = args.workdir
    # Its own live image: the scratch disks qemu-run.sh makes beside one
    # are made once, and the kernel's tests want them as made.
    live = os.path.join(work, "live-along")
    os.makedirs(live, exist_ok=True)
    image = os.path.join(live, "cosmoos.img")
    shutil.copyfile(args.image, image)
    target = os.path.join(work, "along.img")
    ents0 = windows_disk(target, b"along")
    payload = random_bytes(b"payload", 8 << 20)
    ntfs_volume(target, work, 33, 491, payload)
    before = open(target, "rb").read()
    nvram = os.path.join(work, "along-vars.fd")
    firmware_vars(nvram)
    env = {
        "QEMU_VARS": nvram,
        "QEMU_EXTRA": (os.environ.get("QEMU_EXTRA", "") +
                       f" -drive if=none,id=along,format=raw,file={target} -device virtio-blk-pci,drive=along").strip(),
    }
    b = Boot("alongside", image, work, env, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        out = b.run("cosmo-install --list")
        m = need(out, rf"^(\S+)\s+-\s+{ALONG_MIB * MIB_S}\s+{SS}\s", "cosmo-install --list")
        dev = m.group(1)
        m = need(out, rf"^({dev}p?3)\s+{dev}\s+\d+\s+{SS}\s+type=ms-basic-data partuuid=", "--list's partition types")
        data = m.group(1)
        need(out, rf"^{dev}p?4\s+{dev}\s+\d+\s+{SS}\s+type=ms-recovery ", "--list's partition types")
        if re.search(rf"^  free on {dev}:", out, re.M):
            raise Fail(f"alongside: --list shows free space on {dev}, which has none")
        out = b.status(f"cosmo-install --free {dev}", "nofree-status")
        need(out, r"^nofree-status=3$", "--free with no free stretch")
        need(out, rf"^cosmo-install: {dev} has 0 MiB free in one stretch; the install needs \d+ MiB "
                  r"\(cosmo-shrink --check PARTITION says what an NTFS partition can give\)$", "--free with no free stretch")
        out = b.status(f"cosmo-shrink --check {data}", "check-status")
        need(out, r"^check-status=0$", "cosmo-shrink --check")
        m = need(out, rf"^cosmo-shrink: {data} is NTFS: 458 MiB, \d+ MiB in use; it can shrink to (\d+) MiB, "
                      rf"freeing \d+ MiB \(cosmo-shrink --size SIZE {data}\)$", "cosmo-shrink --check")
        smallest = int(m.group(1))
        if not 200 <= smallest < 300:
            raise Fail(f"alongside: cosmo-shrink says {data} can shrink to {smallest} MiB, expected 200 to 299")
        out = b.status(f"cosmo-shrink --size 100M {data}", "small-status")
        need(out, r"^small-status=3$", "cosmo-shrink below what the volume can give")
        need(out, rf"^cosmo-shrink: {data} cannot shrink to 100 MiB: it can shrink to {smallest} MiB ",
             "cosmo-shrink below what the volume can give")
        out = b.status(f"cosmo-shrink --size 300M {data}", "shrink-status")
        need(out, r"^shrink-status=0$", "cosmo-shrink --size 300M")
        need(out, rf"^cosmo-shrink: {data} shrunk from 458 MiB to 300 MiB; Windows checks the volume at its next start$",
             "cosmo-shrink --size 300M")
        need(out, rf"^cosmo-shrink: {dev} has the room for cosmo-install --free {dev}$", "cosmo-shrink --size 300M")
        out = b.status(f"cosmo-shrink --check {data}", "dirty-status")
        need(out, r"^dirty-status=3$", "cosmo-shrink on the volume it shrank")
        need(out, rf"^cosmo-shrink: {data} is marked dirty ", "cosmo-shrink on the volume it shrank")
        out = b.run("cosmo-install --list")
        need(out, rf"^  free on {dev}: sectors {333 * MIB_S}-{491 * MIB_S - 1} \(158 MiB\)$", "--list after the shrink")
        out = b.status(f"cosmo-install --free {dev}", "along-status")
        need(out, r"^along-status=0$", "cosmo-install --free")
        m = need(out, rf"^cosmo-install: installed on {dev}: esp ({dev}p?5), root ({dev}p?6), "
                      r"partuuid ([0-9a-f-]{36})$", "cosmo-install --free")
        partuuid = m.group(3)
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"alongside boot: QEMU exit code {rc}, expected {EXIT_SUCCESS}")
    except Exception:
        b.kill()
        raise
    disk = open(target, "rb").read()
    _, parts = parse_gpt(disk)
    if [p[0] for p in parts] != [1, 2, 3, 4, 5, 6]:
        raise Fail(f"alongside: partitions {parts}")
    _, _, _, f3, l3 = parts[2]
    _, t5, u5, f5, l5 = parts[4]
    _, t6, u6, f6, l6 = parts[5]
    if (f3, l3) != (33 * MIB_S, 333 * MIB_S - 1):
        raise Fail(f"alongside: partition 3 is sectors {f3}-{l3}, expected {33 * MIB_S}-{333 * MIB_S - 1}")
    if (t5, t6, str(u6)) != (ESP_TYPE, ROOT_TYPE, partuuid) or f5 != 333 * MIB_S or l6 != 491 * MIB_S - 1:
        raise Fail(f"alongside: the new partitions are {parts[4:]}")
    # The entries: byte for byte as they were, but partition 3's last sector.
    n = len(disk) // SS
    want = bytearray(ents0[:4 * 128])
    want[2 * 128 + 40:2 * 128 + 48] = (333 * MIB_S - 1).to_bytes(8, "little")
    for elba in (2, n - 33):
        if disk[elba * SS:elba * SS + 4 * 128] != bytes(want):
            raise Fail(f"alongside: the old entries at LBA {elba} changed beyond partition 3's end")
    # The other partitions untouched.
    for idx, first, last in ((1, 1, 17), (2, 17, 33), (4, 491, None)):
        lo, hi = first * MIB_S * SS, (last * MIB_S * SS if last else (n - 33) * SS)
        if disk[lo:hi] != before[lo:hi]:
            raise Fail(f"alongside: partition {idx} changed")
    # The shrunk volume, as its partition is now: consistent, and the file in it.
    vol = os.path.join(work, "ntfs-after.img")
    with open(vol, "wb") as f:
        f.write(disk[33 << 20:333 << 20])
    r = subprocess.run(["ntfsresize", "--check", "--force", "--no-progress-bar", vol], capture_output=True, text=True)
    if r.returncode != 0:
        raise Fail(f"alongside: ntfsresize --check on the shrunk volume: {r.stdout}{r.stderr}")
    r = subprocess.run(["ntfscat", "-f", vol, "/big.bin"], capture_output=True)
    if r.returncode != 0 or r.stdout != payload:
        raise Fail("alongside: /big.bin does not read back from the shrunk volume")
    esp_live = esp_of(open(image, "rb").read())
    if disk[f5 * SS:(l5 + 1) * SS] != esp_live:
        raise Fail("alongside: partition 5 is not the boot ESP byte for byte")
    results.append(f"alongside: PASS in {b.elapsed():.1f}s (no free space: --free refused naming cosmo-shrink; "
                   f"{data} NTFS 458 -> 300 MiB (it can go to {smallest}), consistent to ntfsresize, /big.bin intact; "
                   f"--free on {dev}: esp {f5}-{l5}, root {f6}-{l6})")
    # The live system again, the disk attached: its loader finds the new ESP
    # and gives it an entry, behind the live disk's own: QEMU's is a fixed
    # disk, so it is a copy too (a USB stick is not, and the new ESP's
    # entry is then first).
    b = Boot("alongside-entry", image, work, env, args.timeout)
    try:
        b.wait_text(b"cmdline: ", 0, "the loader")
        b.wait_text(f"on partition {u5}".encode(), 0, "the boot entry for the new ESP")
        b.wait_text(b"\n", 0, "the boot entry's line")
        time.sleep(0.5)
        e = need(b.text(), rf"^boot entry: Boot([0-9A-F]{{4}}) added: CosmoOS on partition {u5}, "
                           r"behind Boot[0-9A-F]{4} in BootOrder$",
                 "the live system's boot entry for the installed copy")
        entry = e.group(1)
    finally:
        b.kill()
    b = Boot("alongside-boot", target, work, {"QEMU_DISKS": "boot", "QEMU_VARS": nvram}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, rf"^boot entry: started from Boot{entry}$", "the alongside boot, from its entry")
        need(log, rf"^boot entry: CosmoOS on partition {u5} is Boot{entry}, which started this boot$",
             "the alongside boot, from its entry")
        m = need(log, r"^init: switched to the disk root (\S+) \(root=boot-disk\)$", "the alongside boot")
        need(log, r"^CosmoOS userland ready$", "the alongside boot")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"alongside-boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"alongside: the live system gives the new ESP Boot{entry}; the disk boots alone from it into root "
                   f"{m.group(1)} in {b.elapsed():.1f}s")


def stage_reboot(args, results, inst, nonce):
    """Boot the installed disk alone, write a file, power off."""
    b = Boot("reboot", inst["target"], args.workdir, {"QEMU_DISKS": "boot"}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        m = need(log, r"^init: switched to the disk root (\S+) \(root=boot-disk\)$", "the installed boot")
        # root=boot-disk found the partition the installer made.
        need(log, rf"^\[ INFO\] root: root=boot-disk is {re.escape(m.group(1))}; init mounts it and switches to it$",
             "the installed boot")
        need(log, r"^\[ INFO\] boot: verified boot, key [0-9a-f]{16} ", "the installed boot")
        need(log, r"^\[ INFO\] vfs: the old root \(ramfs\) is released: \d+ vnodes$", "the installed boot")
        need(log, r"^\[ INFO\] vfs: root switched to cosmofs on \S+; [1-9]\d* mount\(s\) moved onto it$",
             "the installed boot")
        need(log, r"^CosmoOS userland ready$", "the installed /etc/rc")
        # The console's session (U17): the first boot asks for root's
        # password, which then lives hashed in /etc/shadow, root's alone,
        # and the shell came after a login.
        need(log, r"root has no password yet: choose one now\.$", "the first boot's password")
        need(log, r"^passwd: password for root changed by root$", "the first boot's password")
        need(log, r" login: root$", "the login")
        out = b.run("ls -l /etc/shadow; grep -c '^root:\\$6\\$' /etc/shadow; grep '^root:' /etc/passwd")
        need(out, r"^-rw-------\s+1 root\s+root\s", "/etc/shadow readable by root alone")
        need(out, r"^1$", "root's password as a SHA-512 crypt hash")
        need(out, r"^root:x:0:0:", "/etc/passwd naming /etc/shadow")
        no_free_warning(log, "the installed boot's root mount")
        # Roadmap M3: the installed system's console -- and its /etc/rc --
        # is BusyBox ash (/etc/console-shell), which the kernel names 'sh';
        # the native shell would be 'cosmo-sh'.
        rest = log[log.index("init: switched to the disk root"):]
        need(rest, r"^\[ INFO\] process: pid \d+ 'sh' created", "the installed console shell (BusyBox ash)")
        if re.search(r"process: pid \d+ 'cosmo-sh' created", rest):
            raise Fail("the installed system started the native shell, not BusyBox ash")
        out = b.run(f"echo {nonce} > /persist.txt && sync && cat /persist.txt && ls -1 /dev && echo write-ok")
        need(out, r"^write-ok$", "writing /persist.txt")
        need(out, rf"^{nonce}$", "writing /persist.txt")
        need(out, r"^console$", "the installed system's /dev")
        # /tmp is everyone's: 01777, and a uid other than 0 writes there.
        out = b.status("stat -c '%a %u' /tmp && priv -u 1000 -g 1000 touch /tmp/u1000 && "
                       "stat -c '%u' /tmp/u1000", "tmp")
        need(out, r"^tmp=0$", "uid 1000 writing in the installed system's /tmp")
        need(out, r"^1777 0$", "the installed system's /tmp mode (01777, root's)")
        need(out, r"^1000$", "the file uid 1000 made in /tmp")
        need(log, r"^svc: syslogd started$", "the installed boot's services")
        need(log, r"^svc: dropbear started$", "the installed boot's services")
        # The root's own /run, under this boot's ramfs, gets pid files that
        # name pid 1 -- live at every boot, and no service's supervisor --
        # as a /run on the disk kept them before (USR-8). The next boot must
        # start every service regardless. (The umount fails where /run is
        # the disk's, as it was then.)
        out = b.status("{ umount /run 2>/dev/null; true; } && mkdir -p /run/svc && for s in syslogd dropbear hello; do "
                       "echo 1 > /run/svc/$s.pid; echo 1 > /run/svc/$s.child; done && sync && "
                       "cat /run/svc/dropbear.pid", "stale")
        need(out, r"^stale=0$", "stale pid files on the root's own /run")
        # Any user can nest directories as deep as they like. The next boot checks the root, and has to get past them.
        out = b.status("priv -u 1000 -g 1000 sh -c 'cd /tmp && i=0 && while [ $i -lt 100 ]; do mkdir d && cd -P d || exit 1; "
                       "i=$((i+1)); done; pwd | wc -c' && mv /tmp/d /deep && sync", "deep")
        need(out, r"^deep=0$", "a hundred directories, one in the other")
        stage_login_guard(b)
        rc = b.finish()
        # After the shell's next prompt, when poweroff exits first. After a
        # login, finish() powers off (`exit` logs out): init's SIGUSR2
        # handler syncs and says so with its own line.
        need(b.text(), r"^(?:cosmo\$ )?init: (?:disk root synced|power off requested)$", "the installed boot's power-off")
        if rc != EXIT_SUCCESS:
            raise Fail(f"reboot boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"reboot: PASS in {b.elapsed():.1f}s (root {m.group(1)}, wrote /persist.txt; /run a ramfs, "
                   "stale pid files left under it)")


def stage_persist(args, results, inst, nonce):
    """Boot the installed disk again and read the file back."""
    b = Boot("persist", inst["target"], args.workdir, {"QEMU_DISKS": "boot"}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        need(b.text(), r"^init: switched to the disk root \S+ ", "the second installed boot")
        need(b.text(), r"^cosmofs: root checked, 0 findings, 0 repaired$", "a root with a hundred nested directories")
        no_free_warning(b.text(), "the second installed boot's root mount")
        # The stale pid files the last boot left on the root's /run are
        # under this boot's ramfs: every service starts (USR-8).
        if re.search(r"^svc: \S+ is already running$", b.text(), re.M):
            raise Fail("a stale pid file stopped a service from starting (USR-8)")
        for svc in ("syslogd", "dropbear"):
            need(b.text(), rf"^svc: {svc} started$", "services after a boot that left stale pid files")
        out = b.status("svc status dropbear", "svcst")
        need(out, r"^dropbear\s+running \(supervisor \d+\)$", "svc status dropbear after the stale boot")
        out = b.status("grep ' /run ramfs ' /proc/mounts", "run")
        need(out, r"^run=0$", "/run, a ramfs of this boot's")
        out = b.status("cd /deep/$(yes d | head -n 99 | tr '\\n' /) && pwd | wc -c && cd / && rm -r /deep", "deep")
        need(out, r"^deep=0$", "a path through a hundred directories")
        need(out, r"^204$", "the path of the last of them")
        out = b.run("cat /persist.txt && echo read-ok")
        need(out, r"^read-ok$", "reading /persist.txt")
        need(out, rf"^{nonce}$", "reading /persist.txt")
        # Roadmap M6: packages on the installed system, from the repository
        # the installer put on its root, verified by the keys in its /etc.
        out = b.status("pkg update && pkg install hello && hello && pkg list", "pkg-status")
        need(out, r"^pkg-status=0$", "pkg install hello on the installed system")
        need(out, r"^hello, world \(hello 1\.1\)$", "pkg install hello on the installed system")
        need(out, r"^hello\s+1\.1\s+prints a greeting$", "pkg list on the installed system")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"persist boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"persist: PASS in {b.elapsed():.1f}s (read back {nonce}; every service started past stale "
                   "pid files; pkg install hello from "
                   "/var/lib/pkg/repo)")


def stage_usb(args, results, inst):
    """The installed disk, and then the live image, as a disk on USB behind a hub, whose driver finds it after the
    others are in: the root is waited for, and a boot disk without one is not."""
    said = r"^\[ INFO\] root: the disk of root=boot-disk is not there yet: waiting 10 s at most$"
    came = r"^\[ INFO\] root: the disk came after (\d+) ms$"
    env = {"QEMU_DISKS": "boot", "QEMU_DISK_BUS": "usb"}
    b = Boot("usb", inst["target"], args.workdir, env, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        need(b.text(), said, "usb: the disk is late")
        late = need(b.text(), came, "usb: the disk came").group(1)
        m = need(b.text(), r"^init: switched to the disk root (sd\S+) \(root=boot-disk\)$", "usb: the disk's root")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"usb: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    live = Boot("usb-live", args.image, args.workdir, env, args.timeout)
    try:
        live.wait_prompt("the first prompt")
        need(live.text(), said, "usb-live: the disk is late")
        need(live.text(), came, "usb-live: the disk came")
        need(live.text(), r"^init: the boot disk has no CosmoOS root partition; the live root stays$", "usb-live")
        rc = live.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"usb-live: QEMU exit code {rc}")
    except Exception:
        live.kill()
        raise
    results.append(f"usb: PASS (the installed disk behind a hub came {late} ms after the drivers, root {m.group(1)}; "
                   "the live image from there too)")


def stage_grow(args, results, inst, nonce):
    """Roadmap 1.3 R2: the installed disk copied to a disk four times its size boots, its table moved to the end and
    its root partition grown to it; the next boot of the same disk changes nothing."""
    grown = os.path.join(args.workdir, "grown.img")
    shutil.copyfile(inst["target"], grown)
    old_n = os.path.getsize(grown) // SS
    with open(grown, "r+b") as f:
        f.truncate(4 * old_n * SS)
    n = 4 * old_n
    old_parts = parse_gpt(open(inst["target"], "rb").read())[1]
    b = Boot("grow", grown, args.workdir, {"QEMU_DISKS": "boot"}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        m = need(log, rf"^\[ INFO\] part: (\S+): the disk grew after its partition table was written \(backup header "
                      rf"at sector {old_n - 1} of {n}\)$", "the kernel's line for a disk that grew")
        disk = m.group(1)
        need(log, rf"^cosmo-grow: {disk}: the partition table now covers {n} sectors \(it covered {old_n}\)$",
             "cosmo-grow moving the table")
        root_len = old_parts[1][4] - old_parts[1][3] + 1
        m = need(log, rf"^cosmo-grow: ({disk}p?2): (\d+) sectors, was {root_len}$", "cosmo-grow growing the root")
        need(log, rf"^init: switched to the disk root {re.escape(m.group(1))} \(root=boot-disk\)$", "the grown boot")
        # The file system takes the partition (COSMO_MOUNT_GROW): 4 KiB blocks, the partition's whole ones.
        new_blocks = int(m.group(2)) * SS // 4096
        g = need(log, rf"^\[ INFO\] cosmofs: member 0 grows from (\d+) to {new_blocks} blocks$", "the root's pool growing")
        old_blocks = int(g.group(1))
        if old_blocks != root_len * SS // 4096:
            raise Fail(f"the pool grew from {old_blocks} blocks, expected the old partition's {root_len * SS // 4096}")
        no_free_warning(log, "the grown root's mount")
        out = b.run("cat /persist.txt && echo read-ok")
        need(out, rf"^{nonce}$", "the grown disk's /persist.txt")
        out = b.run("df -k / | tail -n 1")
        need(out, rf"^\S+\s+{new_blocks * 4}\s", "df / after the root grew")
        # More than the old root held, free or not: the new blocks are usable. Incompressible (cosmofs compresses
        # records) without /dev/urandom (backlog USR-7): busybox gzipped, appended to itself to 208 MiB, more than the old root's 191 MiB in all.
        # A failed append ends the loop with the file short: its size is checked, not the loop's status.
        out = b.status("gzip -c /bin/busybox > /tmp/g && : > /big && "
                       "while [ $(stat -c %s /big) -lt 218103808 ]; do cat /tmp/g >> /big || break; done; "
                       "sync && [ $(stat -c %s /big) -ge 218103808 ] && sha256sum /big", "big")
        need(out, r"^big=0$", "writing 208 MiB of gzip output on the grown root")
        big_sum = need(out, r"^([0-9a-f]{64})\s+/big$", "the grown root's /big").group(1)
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"grow boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    _, parts = parse_gpt(open(grown, "rb").read())   # both copies valid, the backup on the last sector
    last_usable = n - (16384 // SS) - 2
    if parts[0] != old_parts[0] or parts[1][:4] != old_parts[1][:4] or parts[1][4] != last_usable:
        raise Fail(f"grown: partitions {parts}, expected the ESP unchanged and the root to end at {last_usable}")
    results.append(f"grow: PASS in {b.elapsed():.1f}s ({old_n} -> {n} sectors; root {root_len} -> "
                   f"{parts[1][4] - parts[1][3] + 1} sectors; the host reads both copies at the new end; the pool "
                   f"{old_blocks} -> {new_blocks} blocks; 208 MiB written)")
    # Again: the table fits, and nothing is said.
    b = Boot("grow-again", grown, args.workdir, {"QEMU_DISKS": "boot"}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, r"^init: switched to the disk root \S+ ", "the second boot of the grown disk")
        if re.search(r"the disk grew after|^cosmo-grow:|cosmofs: member 0 grows", log, re.M):
            raise Fail("the second boot of the grown disk grew it again")
        need(log, r"^cosmofs: root checked, 0 findings, 0 repaired$", "the grown root's check at the next boot")
        no_free_warning(log, "the grown root's second mount")
        out = b.run(f"sha256sum /big && df -k / | tail -n 1")
        need(out, rf"^{big_sum}\s+/big$", "/big read back from the grown root")
        need(out, rf"^\S+\s+{new_blocks * 4}\s", "df / at the next boot")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"grow-again boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"grow-again: PASS in {b.elapsed():.1f}s (nothing to do, nothing said; the root checked clean, "
                   "/big read back)")


def stage_fallback(args, results):
    """root= naming a disk with no cosmofs on it: a clear line, the live shell."""
    work = os.path.join(args.workdir, "fallback")
    os.makedirs(work, exist_ok=True)
    image = os.path.join(work, "cosmoos.img")
    shutil.copyfile(args.image, image)
    # The blank scratch disk: vda on both machines. The command line is
    # signed (verified boot), so the image is signed again with the key
    # the build signs with; unsigned, the loader would refuse it.
    mkmanifest.esp_put(image, "::/cosmo/cmdline", b"root=vda\n")
    mkmanifest.resign_image(image, modsign.read_hex_key(args.key, "signing key"))
    b = Boot("fallback", image, args.workdir, {}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, r"^\[ INFO\] root: root=vda is vda; init mounts it and switches to it$", "the fallback boot")
        need(log, r"^init: cannot mount vda \(root=vda\): .*; staying on the live root$", "the fallback boot")
        out = b.run("ls /boot && echo live-ok")
        need(out, r"^live-ok$", "the live shell after a failed root")
        # Its signed command line is not root=boot-disk: an install from it
        # would not boot its own root, so the installer refuses (M5).
        out = b.status("cosmo-install vda", "refuse-status")
        need(out, r"^refuse-status=3$", "cosmo-install from a root=vda image")
        need(out, r"^cosmo-install: this image's signed command line says root=vda, not root=boot-disk; ",
             "cosmo-install from a root=vda image")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"fallback boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"fallback: PASS in {b.elapsed():.1f}s (root=vda unmountable: live shell; cosmo-install refuses "
                   "an image not saying root=boot-disk)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--stages", default="install,alongside,reboot,usb,grow,fallback")
    ap.add_argument("--timeout", type=float, default=240.0, help="per boot")
    ap.add_argument("--key", help="the build's signing key (MODSIGN_KEY); the fallback stage alone needs it")
    args = ap.parse_args()
    if "fallback" in args.stages.split(",") and not args.key:
        ap.error("--key is needed for the fallback stage (its image is signed again)")
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    results = []
    t0 = time.monotonic()
    try:
        stages = args.stages.split(",")
        inst = stage_install(args, results)
        if "alongside" in stages:
            stage_alongside(args, results)
        nonce = f"m2-persisted-{os.getpid()}-{int(time.time())}"
        # grow copies the disk reboot and persist wrote (it reads /persist.txt back): it runs them first.
        if "reboot" in stages or "grow" in stages:
            stage_reboot(args, results, inst, nonce)
            stage_persist(args, results, inst, nonce)
        if "usb" in stages:
            stage_usb(args, results, inst)
        if "grow" in stages:
            stage_grow(args, results, inst, nonce)
        if "fallback" in stages:
            stage_fallback(args, results)
    except Fail as e:
        for r in results:
            print(f"test-install: {r}")
        print(f"test-install: FAIL: {e} (logs in {args.workdir})")
        return 1
    for r in results:
        print(f"test-install: {r}")
    print(f"test-install: PASS in {time.monotonic() - t0:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
