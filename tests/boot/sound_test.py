#!/usr/bin/env python3
"""The sound unit's acceptance test: what a program writes to /dev/dsp is what
comes out of the sound card (docs/drivers/audio/design.md).

    sound_test.py --image cosmoos.img --workdir DIR

The image boots under QEMU with an Intel HD Audio controller and a codec
(`intel-hda`, `hda-output`) whose sound goes to a WAV file on this machine. At
the shell prompt the test plays files it made, and then listens: the recording
is cut in pieces of 20 ms, and each piece's strongest tone is measured on both
sides (Goertzel's filter, at the tones played). It requires:

  a. the driver's line for the card;
  b. a WAV file of one second, 48000 Hz, stereo, 16 bits, a tone of its own on
     each side, written with dd: both tones, for a second, on their own sides,
     as loud as they were written, without a gap;
  c. one of 11025 Hz, mono, 8 bits, a rate the card does not have: its tone on
     both sides at the right pitch and for the right time;
  d. two programs at once: a tone of a second on the left at 32000 Hz, which
     the card then plays at, and one of half a second on the right that begins
     and ends meanwhile, whose 48000 Hz are made to fit;
  e. a file that is no WAV file, plain samples: taken as 48000 Hz stereo;
  f. the same by a Linux program with the Open Sound System's requests
     (tests/linux/lxdsp.c), which sets the rate, the form and the channels;
  g. a Linux program with ALSA's requests (tests/linux/lxalsa.c): half a
     second at the full volume, half a second at half of it, which is an
     eighth as loud, and half a second that it writes into the device's memory;
  h. USB speakers plugged in while the system runs (`usb-audio`, whose sound
     goes to a file of its own): what is played from then on is heard there and
     nowhere else, in packets without a gap; pulled out again, the card plays.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import functools
import http.server
import math
import os
import re
import shutil
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from install_test import Boot, Fail, need  # noqa: E402
from pci_hotplug_test import Qmp  # noqa: E402

T0 = time.monotonic()
CARD_RATE = 48000
PIECE = CARD_RATE // 50   # 20 ms
LOUD = 12000
# In writes of a third of a second. The card starts at the first one, and cat's hold a fiftieth: on a busy machine cat is
# late with its second, and the gap that is heard then is the player's.
PLAY = "dd bs=64k of=/dev/dsp if="


def tone(freq, rate, n, amplitude=LOUD):
    return [int(round(amplitude * math.sin(2 * math.pi * freq * i / rate))) for i in range(n)]


def wav(rate, channels, bits, data):
    fmt = struct.pack("<HHIIHH", 1, channels, rate, rate * channels * bits // 8, channels * bits // 8, bits)
    # A list of notes before the samples and one after them, as editors leave there: neither is sound.
    note = b"LIST" + struct.pack("<I", 26) + b"INFOISFT" + struct.pack("<I", 14) + b"CosmoOS's test"
    body = b"WAVEfmt " + struct.pack("<I", len(fmt)) + fmt + note + b"data" + struct.pack("<I", len(data)) + data + note
    return b"RIFF" + struct.pack("<I", len(body)) + body


def stereo(left, right):
    return b"".join(struct.pack("<hh", a, b) for a, b in zip(left, right))


def strength(samples, freq):
    """The amplitude of `freq` in the samples (Goertzel)."""
    w = 2 * math.pi * freq / CARD_RATE
    c = 2 * math.cos(w)
    s1 = s2 = 0.0
    for x in samples:
        s1, s2 = x + c * s1 - s2, s1
    return 2 * math.sqrt(max(s1 * s1 + s2 * s2 - c * s1 * s2, 0.0)) / len(samples)


def hear(path, tones):
    """The recording's pieces: for each side the tone of `tones` that is loudest and how loud, or (0, 0) for silence.
    The sizes in the file's header are written only when QEMU ends properly, so what follows it is taken whole."""
    raw = open(path, "rb").read()
    at = raw.index(b"data") + 8
    n = (len(raw) - at) // 4
    flat = struct.unpack(f"<{2 * n}h", raw[at:at + 4 * n])
    pieces = []
    for i in range(0, n - PIECE + 1, PIECE):
        sides = []
        for side in (0, 1):
            s = flat[2 * i + side:2 * (i + PIECE) + side:2]
            if max(s) - min(s) < 200:
                sides.append((0, 0))
                continue
            sides.append(max(((strength(s, f), f) for f in tones))[::-1])
        pieces.append(tuple(sides))
    return pieces


def runs(pieces):
    """The sounds, each of one tone from its beginning to a silence or to another tone: [(left tone, right tone, how
    many pieces, the quietest whole piece)]. The pieces that a sound begins and ends in are counted, and not
    measured: they are partly silence, or partly the next sound. One piece alone is the end of a sound and the
    beginning of the next, which the card, stopped in between, has put side by side."""
    out, now = [], []
    for piece in pieces + [((0, 0), (0, 0))]:
        tones = (piece[0][0], piece[1][0])
        if now and tones != now[0][0]:
            whole = now[1:-1] or now
            if len(now) > 1:
                out.append((*now[0][0], len(now), min(a for _, la, ra in whole for a in (la, ra) if a)))
            now = []
        if tones != (0, 0):
            now.append((tones, piece[0][1], piece[1][1]))
    return out


def on_left(pieces, tone):
    """The sounds of `tone` on the left, whatever is on the right: as runs. The piece in which another program begins
    or ends on the right can measure there as any tone, and `runs` then takes it for a sound of its own and leaves it
    out, up to four of them around one other sound; what the left plays goes on through all of them."""
    return [r for r in runs([(left, (0, 0)) for left, _ in pieces]) if r[0] == tone]


def expect(name, got, left, right, seconds, results, loud=LOUD):
    """One run of these two tones for the time, about as loud as it should be; a gap would have made two of it."""
    if got[:2] != (left, right):
        raise Fail(f"{name}: heard {got[0]} Hz on the left and {got[1]} Hz on the right, not {left} and {right}")
    length = got[2] / 50
    if abs(length - seconds) > 0.045:
        raise Fail(f"{name}: heard for {length:.2f} s, not {seconds} s")
    if not 0.85 * loud <= got[3] <= 1.1 * loud:
        raise Fail(f"{name}: {got[3]:.0f} in a piece, which should be {loud}")
    results.append(f"{name}: {left} Hz and {right} Hz for {length:.2f} s")


def say(b, pattern, what, timeout=30):
    """The system's line of this pattern, once it is there."""
    end = time.monotonic() + timeout
    while not re.search(pattern, b.text(), re.M) and time.monotonic() < end:
        time.sleep(0.1)
    return need(b.text(), pattern, what)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=180.0)
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    www = os.path.join(args.workdir, "www")
    os.makedirs(www)

    files = {
        "a.wav": wav(48000, 2, 16, stereo(tone(500, 48000, 48000), tone(1200, 48000, 48000))),
        "b.wav": wav(11025, 1, 8, bytes(128 + v // 256 for v in tone(700, 11025, 11025))),
        "c.wav": wav(32000, 2, 16, stereo(tone(900, 32000, 32000), [0] * 32000)),
        "e.wav": wav(48000, 2, 16, stereo([0] * 24000, tone(1300, 48000, 24000))),
        "z.wav": wav(48000, 2, 16, bytes(1920)),
        "d.raw": stereo(tone(1500, 48000, 24000), tone(1500, 48000, 24000)),
    }
    for name, data in files.items():
        with open(os.path.join(www, name), "wb") as f:
            f.write(data)

    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):
            pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=www))
    threading.Thread(target=srv.serve_forever, daemon=True).start()

    record = os.path.join(args.workdir, "heard.wav")
    usb = os.path.join(args.workdir, "heard-usb.wav")
    results = []
    b = Boot("sound", args.image, args.workdir, {
        "QEMU_EXTRA": f"-audiodev wav,id=snd,path={record},out.frequency={CARD_RATE},out.channels=2,out.format=s16 "
                      "-device intel-hda -device hda-output,audiodev=snd "
                      f"-audiodev wav,id=usbsnd,path={usb},out.frequency={CARD_RATE},out.channels=2,out.format=s16",
    }, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        line = need(b.text(), r"^\[ INFO\] hda: (\S+): /dev/dsp plays here, on \d+ converter\(s\)$", "the card's line")
        results.append(f"a. {line.group(0)[8:]}")
        for name in files:
            need(b.status(f"wget -q -O /tmp/{name} http://10.0.2.2:{srv.server_port}/{name}", "got"), r"^got=0$", name)
        need(b.status(f"{PLAY}/tmp/a.wav", "a"), r"^a=0$", "a.wav played")
        b.run("sleep 1")
        need(b.status(f"{PLAY}/tmp/b.wav", "b"), r"^b=0$", "b.wav played")
        b.run("sleep 1")
        # dd says at its end what it copied: the background one's words can fall into the prompt that the test waits for.
        need(b.status(f"{PLAY}/tmp/c.wav 2>/dev/null & sleep 0.2; {PLAY}/tmp/e.wav", "two"), r"^two=0$",
             "a second program that plays beside the first")
        b.run("sleep 2")
        need(b.status(f"{PLAY}/tmp/d.raw", "d"), r"^d=0$", "plain samples played")
        b.run("sleep 1")
        out = b.status("/boot/tests/linux/lxdsp", "lx")
        for part in ("requests", "play", "reset"):
            need(out, rf"^lxdsp: {part} ok$", f"the Linux program's part {part}")
        need(out, r"^lx=0$", "the Linux program's status")
        b.run("sleep 1")
        out = b.status("/boot/tests/linux/lxalsa", "lx")
        for part in ("card", "refine", "play", "volume", "memory", "late"):
            need(out, rf"^lxalsa: {part} ok$", f"ALSA's part {part}")
        need(out, r"^lx=0$", "the status of ALSA's program")
        b.run("sleep 1")
        q = Qmp(b.qmp_path, time.monotonic() + 30)
        q.cmd("device_add", driver="usb-audio", id="speakers", bus="xhci0.0", audiodev="usbsnd")
        line = say(b, r"\[ INFO\] usb_audio: (\S+): /dev/dsp plays here$", "the speakers' line")
        results.append(f"h. {line.group(0)[8:]}")
        need(b.status(f"{PLAY}/tmp/a.wav", "ua"), r"^ua=0$", "a.wav played on them")
        b.run("sleep 1")
        need(b.status(f"{PLAY}/tmp/b.wav", "ub"), r"^ub=0$", "b.wav played on them")
        b.run("sleep 1")
        # Forty beginnings, of 10 ms of silence. About one in eight finds the ring dry after its first packet, and the
        # controller says so; that is no packet's end (DRV-42).
        b.run("cd /tmp")
        need(b.status("/bin/sh -c 'i=0; while [ $i -lt 40 ]; do cat z.wav > /dev/dsp; sleep 0.1; i=$((i+1)); done'", "uz"),
             r"^uz=0$", "forty short sounds")
        q.cmd("device_del", id="speakers")
        say(b, r"\[ INFO\] usb_audio: \S+ removed$", "the speakers' removal")
        early = re.search(r"xhci\d+: \S+ ep 0x\w+: completion code \d+", b.text())
        if early:
            raise Fail(f"h. a packet for the speakers came back with an error: {early.group(0)}")
        need(b.status(f"{PLAY}/tmp/d.raw", "ud"), r"^ud=0$", "d.raw played on the card again")
        b.run("sleep 1")
    except Fail as e:
        print(f"test-sound: FAIL: {e} (logs in {args.workdir})")
        return 1
    finally:
        b.kill()
        srv.shutdown()
    try:
        pieces = hear(record, (500, 700, 900, 1200, 1300, 1500, 1750, 2000, 2500, 3000))
        heard = runs(pieces)
        if len(heard) != 11:
            raise Fail(f"heard {len(heard)} sounds, not 11: " +
                       ", ".join(f"{l}/{r} Hz {n / 50:.2f} s" for l, r, n, _ in heard))
        expect("b. 48000 Hz stereo", heard[0], 500, 1200, 1.0, results)
        expect("c. 11025 Hz mono, 8 bits", heard[1], 700, 700, 1.0, results)
        alone, both, after = heard[2:5]
        expect("d. two programs, both", both, 900, 1300, 0.5, results)
        whole = on_left(pieces, 900)
        if len(whole) != 1:
            raise Fail("d. the first of them has a gap: " + ", ".join(f"{n / 50:.2f} s" for _, _, n, _ in whole))
        expect("d. the first of them, in all", whole[0], 900, 0, 1.0, results)
        if alone[:2] != (900, 0) or after[:2] != (900, 0):
            raise Fail(f"d. heard {alone} and {after} before and after the second program")
        expect("e. plain samples", heard[5], 1500, 1500, 0.5, results)
        expect("f. a Linux program, OSS", heard[6], 2000, 2000, 0.5, results)
        expect("g. a Linux program, ALSA", heard[7], 2500, 2500, 0.5, results)
        expect("g. at half the volume", heard[8], 3000, 3000, 0.5, results, LOUD // 8)
        expect("g. from the device's memory", heard[9], 1750, 1750, 0.5, results)
        there = runs(hear(usb, (500, 700, 900, 1200, 1300, 1500, 1750, 2000, 2500, 3000)))
        if len(there) != 2:
            raise Fail(f"heard {len(there)} sounds from the USB speakers, not 2: " +
                       ", ".join(f"{l}/{r} Hz {n / 50:.2f} s" for l, r, n, _ in there))
        expect("h. on USB speakers, 48000 Hz stereo", there[0], 500, 1200, 1.0, results)
        expect("h. on USB speakers, 11025 Hz mono", there[1], 700, 700, 1.0, results)
        expect("h. on the card again", heard[10], 1500, 1500, 0.5, results)
    except Fail as e:
        for r in results:
            print(f"test-sound: {r}")
        print(f"test-sound: FAIL: {e} (the recording is {record})")
        return 1
    for r in results:
        print(f"test-sound: {r}")
    print(f"test-sound: PASS in {time.monotonic() - T0:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
