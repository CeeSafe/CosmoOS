#!/usr/bin/env python3
"""The long run (docs/userland/testing.md, "test-soak"; roadmap 1.3 K3).

    soak_test.py --image cosmoos.img --workdir DIR --minutes M
                 [--suite testsuite.tgz --suite-config CONFIG] [--timeout S]

The system is installed to a disk and booted from it on QEMU's user
network, and then does one round after another of tests/soak/round.sh
until --minutes have passed: files written, copied, cut, snapshotted and
deleted; programs, pipelines, signals; a package installed and removed;
four downloads at a time; BusyBox's own test suite. Meanwhile logins over
ssh come and go, four at a time, each checked. A round ends quiet and
reports the memory in use that is not cache, and the processes.

It fails when a round does, when the kernel's log has a panic, a lock
report, a lockup or a warning of a stack nearly full, when a command does
not answer in ten minutes, or when something is kept: the least memory in
use in the last third of the rounds above the most in the first third
(the first three rounds, which fill caches, left out) by more than
SLACK_PAGES, or more processes at the end than after the first round. So
a short run finds what a round breaks and a fast leak; what leaks a page
an hour takes the 72 hours of the roadmap's acceptance. rounds.csv in the
work directory has every round, to look at while it runs.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import hashlib
import os
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import install_test  # noqa: E402
from install_test import Boot, Fail, need  # noqa: E402
from net_login_test import free_port, ssh_run, ssh_wait, start_http  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SLACK_PAGES = 256      # 1 MiB
WARM_UP = 3
ROUND_S = 600          # a command that answers later than this hangs
TROUBLE = [r"KERNEL PANIC", r"BUG:", r"\] (soft|hard) lockup:", r"^\[WATCHDOG\] no progress",
           r"stack: thread \d+ '.*' used \d+ of \d+ bytes, over 75%", r"lockdep: (?!on\b)", r"SOAK: FAIL"]


class Logins(threading.Thread):
    """Four logins at a time, until told to stop: what each says is checked. (An ssh server
    turns away the sixth of one address that has not logged in yet.)"""

    def __init__(self, work, port):
        super().__init__(daemon=True)
        self.work, self.port = work, port
        self.stop, self.done, self.failed = threading.Event(), 0, []

    def one(self, i):
        try:
            rc, out = ssh_run(self.work, self.port, True, f"seq 1 3000 | sha256sum; echo login-{i}", timeout=180)
        except subprocess.TimeoutExpired:
            rc, out = -1, "no answer in 180 s"
        want = hashlib.sha256("".join(f"{n}\n" for n in range(1, 3001)).encode()).hexdigest()
        if rc != 0 or want not in out or f"login-{i}" not in out:
            self.failed.append(f"login {i}: status {rc}: {out.strip()[-200:]}")
        self.done += 1

    def run(self):
        i = 0
        while not self.stop.is_set():
            batch = [threading.Thread(target=self.one, args=(i + k,)) for k in range(4)]
            for t in batch:
                t.start()
            for t in batch:
                t.join()
            i += 4
            self.stop.wait(5)


def kept(used, procs):
    """What the rounds kept, as a sentence, or None."""
    u, p = used[WARM_UP:], procs
    if p[-1] > p[0]:
        return f"{p[-1]} processes at the end, {p[0]} after the first round"
    third = len(u) // 3
    if third == 0:
        return None
    first, last = max(u[:third]), min(u[-third:])
    if last > first + SLACK_PAGES:
        per = (statistics.median(u[-third:]) - statistics.median(u[:third])) / (len(u) - third)
        return (f"memory kept: at least {last} pages in use in the last {third} rounds, at most {first} in the first; "
                f"about {per:.1f} pages a round")
    return None


def soak(args, results, inst):
    work = args.workdir
    www = os.path.join(work, "www")
    os.makedirs(www, exist_ok=True)
    blob = os.urandom(1 << 20)
    for name, data in (("blob.bin", blob), ("blob.sha", f"{hashlib.sha256(blob).hexdigest()}  -\n".encode())):
        with open(os.path.join(www, name), "wb") as f:
            f.write(data)
    shutil.copy(os.path.join(ROOT, "tests", "soak", "round.sh"), www)
    fetch = ["round.sh"]
    if args.suite:
        shutil.copy(args.suite, os.path.join(www, "testsuite.tgz"))
        shutil.copy(args.suite_config, os.path.join(www, "busybox.config"))
        shutil.copy(os.path.join(ROOT, "tests", "busybox", "suite.sh"), www)
        fetch += ["suite.sh"]
    srv, port = start_http(www)
    url = f"http://10.0.2.2:{port}"
    ssh_port = free_port()
    key = os.path.join(work, "id_ed25519")
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "soak", "-f", key], check=True)
    pub = open(key + ".pub").read().strip()
    b = Boot("soak", inst["target"], work,
             {"QEMU_DISKS": "boot", "QEMU_NET_HOSTFWD": f"tcp:127.0.0.1:{ssh_port}-:22"}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        b.per_command(ROUND_S)
        out = b.run(f"mkdir -p /root/soak /root/.ssh && echo '{pub}' > /root/.ssh/authorized_keys && cd /root/soak && "
                    + " && ".join(f"wget -q {url}/{f}" for f in fetch) + " && echo fetched")
        need(out, r"^fetched$", "the round's script")
        if args.suite:
            out = b.run("mkdir -p /boot/tests/busybox && cd /boot/tests/busybox && "
                        f"wget -q {url}/testsuite.tgz && wget -q {url}/busybox.config && echo fetched")
            need(out, r"^fetched$", "BusyBox's test suite")
        ssh_wait(work, ssh_port, strict=False)
        used, procs, seen = [], [], 0
        t0 = time.monotonic()
        with open(os.path.join(work, "rounds.csv"), "w") as csv:
            csv.write("round,seconds,pages_used,processes,failed,logins\n")
            # The logins run while a round does, and rest while it is quiet: they are started and ended around it.
            while time.monotonic() - t0 < args.minutes * 60 or len(used) <= WARM_UP:
                n = len(used) + 1
                logins = Logins(work, ssh_port)
                logins.start()
                out = b.run(f"sh /root/soak/round.sh {n} {url} &")
                b.run("wait_for=$!; while [ -z \"$(ls /root/soak/quiet 2>/dev/null)\" ] && kill -0 $wait_for 2>/dev/null; "
                      "do sleep 1; done; echo quiet")
                logins.stop.set()
                logins.join()
                seen += logins.done
                b.run("touch /root/soak/go; wait; rm -f /root/soak/go /root/soak/quiet")
                m = re.search(rf"^SOAK: round {n} used=(\d+) procs=(\d+) failed=(\d+)$", b.text(), re.M)
                if not m:
                    raise Fail(f"round {n} did not end")
                used.append(int(m.group(1)))
                procs.append(int(m.group(2)))
                csv.write(f"{n},{time.monotonic() - t0:.0f},{used[-1]},{procs[-1]},{m.group(3)},{seen}\n")
                csv.flush()
                if logins.failed:
                    raise Fail(f"round {n}: {logins.failed[0]}")
                for pat in TROUBLE:
                    hit = re.search(pat, b.text(), re.M)
                    if hit:
                        line = b.text()[hit.start():].splitlines()[0]
                        raise Fail(f"round {n}: {line}")
        rc = b.finish()
        if rc != install_test.EXIT_SUCCESS:
            raise Fail(f"QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    finally:
        srv.shutdown()
    held = kept(used, procs)
    if held:
        raise Fail(held)
    results.append(f"{len(used)} rounds in {(time.monotonic() - t0) / 60:.0f} minutes, {seen} logins; memory in use "
                   f"{used[WARM_UP]} pages after round {WARM_UP + 1}, {used[-1]} after the last; {procs[-1]} processes")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--minutes", type=float, default=72 * 60)
    ap.add_argument("--suite")
    ap.add_argument("--suite-config")
    ap.add_argument("--timeout", type=float, default=240.0, help="to the first prompt")
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    results = []
    try:
        inst = install_test.stage_install(args, results)
        soak(args, results, inst)
    except Fail as e:
        for r in results:
            print(f"test-soak: {r}")
        print(f"test-soak: FAIL: {e} (logs in {args.workdir})")
        return 1
    for r in results:
        print(f"test-soak: {r}")
    print("test-soak: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
