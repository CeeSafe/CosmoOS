#!/usr/bin/env python3
"""Prove three faults of what TCP does after something was sent again (NET-8;
docs/audit/2026-12-25-tcp-timestamps-report.md, "Two faults on the way").

    tcp-again-probe.py [--old backoff|fin|hole] [--tree REV]

Builds and runs tests/host/test_tcp and test_tcp_link.
  fixed          both pass.
  --old backoff  any progress takes a timeout's doublings back, with nothing
                 timed since: a way longer than the timeout sends nearly
                 everything twice, and the transfer is too slow.
  --old fin      a FIN that is acknowledged after a timeout does not count, and
                 goes again with a number that nobody acknowledges.
  --old hole     the segment that fills the last hole is acknowledged 40 ms
                 late.

The code is the same on every architecture, so no machine is booted. The build
is in a throwaway worktree. Exit 0 when the mode shows what it should, else 1.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FILE = "kernel-services/network/tcp.cee"
# mode: the line as it is, as it was, and what one of the two tests says to that
OLD = {
    "backoff": ("        pb.rexmit_count = 0;\n        disarmRexmit(p); // progress",
                "        if (pb.rexmit_count != 0 && pb.srtt_ns != 0) {\n            setRto(p);\n        }\n"
                "        pb.rexmit_count = 0;\n        disarmRexmit(p); // progress",
                "s1.rto_fires - s0.rto_fires <= l->most_timeouts"),
    "fin": ("if (finOut(p) && ack == pb.snd_max) {", "if (pb.fin_sent && ack == pb.snd_max) {",
            "tcp_state_of(p) == TCP_FIN_WAIT_2"),
    "hole": ("if (pb.delack_pending || hole) {", "if (pb.delack_pending || pb.ooo.held.n != 0) {",
             "stamps(7000, &val, &ecr, &ack) == 0 && ecr == 5040"),
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--old", choices=sorted(OLD))
    ap.add_argument("--tree", default="HEAD")
    a = ap.parse_args()
    (ROOT / "out").mkdir(exist_ok=True)
    tree = Path(tempfile.mkdtemp(prefix="tap-", dir=ROOT / "out"))
    tree.rmdir()
    subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(tree), a.tree], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        if a.old:
            new, old, _ = OLD[a.old]
            text = (tree / FILE).read_text()
            if text.count(new) != 1:
                sys.exit(f"{FILE}: anchor not found exactly once: {new!r}")
            (tree / FILE).write_text(text.replace(new, old))
        make = "gmake" if sys.platform == "darwin" else "make"
        tests = [tree / "out" / "x86_64-debug" / "host" / n for n in ("test_tcp", "test_tcp_link")]
        built = subprocess.run([make, "-C", str(tree), "-j2", "ARCH=x86_64", "BUILD=debug", *map(str, tests)], text=True,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if built.returncode != 0:
            sys.exit(f"the tests do not build:\n{built.stdout[-2000:]}")
        runs = [subprocess.run([str(t)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) for t in tests]
        fails = [ln.strip().replace(str(tree) + "/", "") for r in runs for ln in r.stdout.splitlines() if "FAIL " in ln]
        if a.old:
            ok = any(OLD[a.old][2] in ln for ln in fails)
        else:
            ok = not fails and all(r.returncode == 0 for r in runs)
        print(f"PROBE: {'PASS' if ok else 'FAIL'} mode={a.old or 'fixed'}: {'; '.join(fails) or 'both tests pass'}")
        return 0 if ok else 1
    finally:
        subprocess.run(["git", "-C", str(ROOT), "worktree", "remove", "--force", str(tree)])


if __name__ == "__main__":
    sys.exit(main())
