#!/usr/bin/env python3
"""CosmoOS's TCP against Linux's, over a virtual cable
(docs/kernel-services/network/testing.md, "Against Linux").

    tcp-linux-peer.py --peer BINARY [--mb 40] [--case NAME]...

CosmoOS's end is its network stack built for the host (tests/host/tcp_peer.c,
`make out/<arch>-debug/host/tcp_peer`), Linux's is this machine's kernel, on a
TAP device this script makes: it needs Linux and root, and nothing else runs
it. Each case holds every frame on its way for half a round trip, and loses
one in so many. Both directions; every byte is checked. Exit 0 when each case
arrived whole, with the three options agreed.
"""
import argparse
import fcntl
import os
import socket
import struct
import subprocess
import sys
import threading

NAME = b"czpeer"
THEM, US, MASK = "10.99.0.1", "10.99.0.2", "255.255.255.0"
PORT = 9000
PERIOD = 1048573   # of the bytes sent: no multiple of a block or a segment
# name, one way in ms, one frame lost in
CASES = [("near", 0, 0), ("40 ms", 20, 0), ("40 ms, 1 in 1000 lost", 20, 1000), ("10 ms, 1 in 100 lost", 5, 100)]
TUNSETIFF, SIOCGIFFLAGS, SIOCSIFFLAGS, SIOCSIFADDR, SIOCSIFNETMASK = 0x400454CA, 0x8913, 0x8914, 0x8916, 0x891C


def cable() -> int:
    tap = os.open("/dev/net/tun", os.O_RDWR | os.O_NONBLOCK)
    fcntl.ioctl(tap, TUNSETIFF, struct.pack("16sH22x", NAME, 0x1002))   # IFF_TAP | IFF_NO_PI
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        for request, address in ((SIOCSIFADDR, THEM), (SIOCSIFNETMASK, MASK)):
            fcntl.ioctl(s, request, struct.pack("16sHH4s16x", NAME, socket.AF_INET, 0, socket.inet_aton(address)))
        flags = struct.unpack("16sH22x", fcntl.ioctl(s, SIOCGIFFLAGS, struct.pack("16sH22x", NAME, 0)))[1]
        fcntl.ioctl(s, SIOCSIFFLAGS, struct.pack("16sH22x", NAME, flags | 1))
    return tap


def expected(total: int) -> bytes:
    """tcp_peer's byte_at(i) for each i."""
    step, mask, v, one = 0x9E3779B97F4A7C15, (1 << 64) - 1, 0, bytearray()
    for _ in range(PERIOD):
        one.append(v >> 56)
        v = (v + step) & mask
    return (bytes(one) * (total // PERIOD + 1))[:total]


def options(s: socket.socket) -> str:
    said = s.getsockopt(socket.IPPROTO_TCP, socket.TCP_INFO, 104)[5]
    return ("window scaling" if said & 4 else "no window scaling") + (", SACK" if said & 2 else ", no SACK") + \
        (", timestamps" if said & 1 else ", no timestamps")


def linux_end(sending: bool, data: bytes, listener: socket.socket, out: dict) -> None:
    try:
        if sending:   # CosmoOS sends
            s, _ = listener.accept()
            got = bytearray()
            while piece := s.recv(1 << 20):
                got += piece
            out["options"], out["ok"] = options(s), bytes(got) == data
        else:
            s = socket.create_connection((US, PORT), timeout=30)
            s.settimeout(60)
            s.sendall(data)
            out["options"], out["ok"] = options(s), True
        s.close()
    except OSError as e:
        out["options"], out["ok"] = str(e), False


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--peer", required=True)
    ap.add_argument("--mb", type=int, default=40)
    ap.add_argument("--case", action="append")
    args = ap.parse_args()
    total = args.mb * 1000000
    data = expected(total)
    bad = 0
    for name, delay, lose in CASES:
        if args.case and name not in args.case:
            continue
        for way in ("send", "receive"):
            tap = cable()
            listener = socket.create_server((THEM, PORT))
            peer = subprocess.Popen([args.peer, str(tap), way, str(total), str(delay), str(lose)], pass_fds=[tap],
                                    stdout=subprocess.PIPE, text=True)
            os.close(tap)
            peer.stdout.readline()
            out: dict = {}
            t = threading.Thread(target=linux_end, args=(way == "send", data, listener, out), daemon=True)
            t.start()
            said = peer.stdout.readline().strip()
            peer.wait()
            t.join(10)
            listener.close()
            ok = peer.returncode == 0 and out.get("ok") and out["options"] == "window scaling, SACK, timestamps"
            bad += not ok
            print(f"{'ok  ' if ok else 'FAIL'} CosmoOS {way + 's':8} {args.mb} MB, {name}: {said}; {out.get('options')}", flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
