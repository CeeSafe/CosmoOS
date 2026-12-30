#!/usr/bin/env python3
"""Roadmap 1.3 R3's acceptance test: the cross-built ports, installed with
`pkg install` on an installed system and run (docs/pkg/testing.md,
"test-ports"; docs/pkg/design.md, "Cross-built ports").

    ports_test.py --image cosmoos.img --repo SERVER_REPO --sign-key KEY --arch ARCH --workdir DIR

The live image installs itself on a blank disk (install_test.stage_install).
The installed system then boots on QEMU user networking with its ssh port
forwarded, and this harness serves the ports repository (--repo, `make
server-ports`'s, made a network one by `pkgbuild.py publish` as
scripts/publish-repo.py does) over HTTPS from 127.0.0.1 (the guest's
10.0.2.2) with test certificates made for the run (tests/boot/tlstest.py).

  a. `pkg update && pkg install nano` from that repository, the package
     fetched from the server.
  c. `pkg install curl`; `curl -fsS` of a file the harness serves over HTTPS
     (the test CA in the system's bundle, which curl reads) gives its
     bytes, and curl refuses the same file from a server whose certificate
     another CA signed (exit 60), with nothing requested from that server.
  g. `pkg install git`; `git clone` over HTTPS of a repository the harness
     made for the run (two commits, served as files: git's dumb HTTP
     protocol) gives its files and history; a commit in the clone makes the
     third; `git fsck` finds nothing wrong.
  b. nano under a terminal: an ssh session (`ssh -tt` under a host pty,
     pty_keys, TERM=xterm-256color) runs `nano FILE`, types a line,
     writes it out (^O, Enter) and leaves (^X);
     the file holds the line, and the session drew nano's title bar.
  s. `pkg install openssh-server` (openssh-client with it, its dependency);
     `svc start sshd`: port 22 now answers with OpenSSH's banner, not
     dropbear's. A key login from the host; a forward through it refused
     (`ssh -W`), as dropbear refuses one; `scp` both ways, byte for byte
     (the sftp subsystem: the base system's sftp-server); then, on the
     target, its own ssh-keygen and ssh -V, and its own ssh and scp (200000
     bytes there and back) to its own sshd over loopback (backlog NET-25).
  t. `pkg install ceessh`; `svc start ceesshd`: port 22 answers as ceessh,
     with the host key sshd made, so the host's known_hosts still holds. A
     key login, an exit status, a login shell on a terminal, a forward
     refused, `scp` of 2000000 bytes both ways and an `sftp` batch (its own
     sftp server), and the target's own ssh over loopback. Then its own
     rsync, turned on in its configuration: each rsync the host has (rsync,
     and macOS's openrsync) copies a tree there and back three times, with
     changes, `--delete` and `-z` between, and it is the same each time.
     A key that is for its rsync in one folder copies there and back, and
     gets neither out of the folder nor a command nor sftp.
     Then the package removed and dropbear back on port 22.
  q. `pkg install sqlite`; a database in write-ahead-log mode with an index
     and a full-text table, ten thousand rows written in one transaction,
     read back by a second process, and found sound (`integrity_check`).
  v. `pkg install valkey`; its service, which keeps no privilege, answers
     `valkey-cli`, serves valkey-benchmark's twenty clients, and after a
     restart still has what it was given (its append-only file).
  o. `pkg install openssl`; a key and a certificate made and checked, and
     `s_client` against the harness, the system's authorities trusted.
  y. `pkg install python`; tests/pyport/check.py: files, a database,
     programs, threads, processes, fifty asyncio clients, HTTPS and a
     certificate it must refuse; as an ordinary user too, who writes no
     compiled module.
  m. `pkg install make`: a makefile whose parts are built side by side, only
     what changed again, and a failure that is one; and zlib, whose own test
     passes. make itself and BusyBox are test-selfhost's.
  e. `pkg install ceesafec`: a CeeSafe program with threads and sockets built
     by it and the system's cc, and one it refuses; the C it makes of some of
     the kernel's sources, the same as this machine's ceesafec makes; then
     the compiler built from its own C by the system's cc, and the same again
     with that one.
  p. `pkg install ports`, then `pkg build` on the system itself: hello, the
     fortunes and fortune, which is refused before them; a library, zlib,
     from its source archive, which is refused unopened while it is another
     than the recipe names, and a program built with it once installed; a
     port that says who built it and what it could reach, whose build leaves
     a process behind; one whose build and one whose test fails; and a
     package that is refused where the key that signed it is not trusted.
  u. `pkg install tmux`; a session started in one ssh connection, detached,
     and found again by the next with its window as it was.
  z. No program a port installs met a system call the Linux personality
     lacks: the kernel's log (a debug kernel's: the lines are DEBUG) has
     no `unimplemented system call` line naming one. A probe compiled on
     the target by tcc makes such a call first, and its line must be
     there, so the check is seen to work.

Exit 0 PASS, 1 FAIL.
"""
import argparse
import fcntl
import hashlib
import io
import os
import pty
import re
import select
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import termios
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import install_test  # noqa: E402  (Boot, Fail, need, stage_install)
import tlstest  # noqa: E402
from install_test import Boot, Fail, need  # noqa: E402
from net_login_test import WIN_COLS, WIN_ROWS, free_port, ssh_base, ssh_run, ssh_wait, xfer, xfer_base  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PKGBUILD = os.path.join(ROOT, "tools", "pkgbuild.py")
DAY = 86400
install_test.TARGET_MIB = 512   # every port installed, and what steps m and e unpack and build beside them
# The programs the ports install: a call the Linux personality lacks, made by
# one of them, fails the test (z). The base system's are reported, not judged.
PORT_PROGRAMS = {"nano", "curl", "git", "git-remote-https", "git-remote-http", "ssh", "scp", "sftp", "ssh-keygen",
                 "sshd", "sshd-session", "sshd-auth", "ceesshd", "sqlite3", "valkey-server", "valkey-cli",
                 "valkey-benchmark", "tmux", "tmux: server", "tmux: client", "openssl", "python3", "perl", "make",
                 "ceesafec", "ceesafec2", "work", "work-static", "work2"}


def utc(t):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(t))


def publish(www, built, key, serial):
    """The built repository made a network one, as scripts/publish-repo.py
    makes it: INDEX.90 and INDEX, one serial, and every package."""
    d = os.path.join(www, "ports")
    os.makedirs(d, exist_ok=True)
    for f in sorted(os.listdir(built)):
        if f.endswith(".cpk"):
            shutil.copy(os.path.join(built, f), os.path.join(d, f))
    for out, days in (("INDEX.90", 90), ("INDEX", 30)):
        r = subprocess.run([sys.executable, PKGBUILD, "publish", "--index", os.path.join(built, "INDEX"),
                            "--sign-key", key, "--serial", str(serial), "--days", str(days),
                            "--published", utc(time.time() - DAY), "--out", os.path.join(d, out)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise Fail(f"pkgbuild.py publish: {r.stderr.strip()[-400:]}")


def login_key(work, b):
    """A key for root's logins, typed into authorized_keys on the console."""
    key = os.path.join(work, "id_ed25519")
    for f in (key, key + ".pub", os.path.join(work, "known_hosts")):
        if os.path.exists(f):
            os.unlink(f)
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "ports-test", "-f", key], check=True)
    pub = open(key + ".pub").read().strip()
    out = b.status(f"mkdir -p /root/.ssh && echo '{pub}' > /root/.ssh/authorized_keys", "key")
    need(out, r"^key=0$", "root's authorized_keys")


def pty_keys(work, port, steps, marker, timeout=120):
    """ssh -tt under a host pty, as net_login_test.ssh_pty_session, but
    typing raw keys: each step is (bytes, what to wait for after it, or
    None). A terminal's Enter is CR, which a full-screen program reads as
    Enter; the LF ssh_pty_session ends each line with is ^J, which nano
    reads as Justify. The session's whole output once `marker` was seen."""
    master, slave = pty.openpty()
    p = None
    try:
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", WIN_ROWS, WIN_COLS, 0, 0))
        p = subprocess.Popen(ssh_base(work, port, True)[:-1] + ["-tt", "root@127.0.0.1"], stdin=slave,
                             stdout=slave, stderr=slave, close_fds=True, start_new_session=True)
    finally:
        os.close(slave)
    out = b""
    t_end = time.monotonic() + timeout

    def pump(until, secs, start=0):
        """Read until `until` appears in what arrived from `start` on."""
        nonlocal out
        end = min(t_end, time.monotonic() + secs)
        while time.monotonic() < end and (until is None or until not in out[start:]):
            r, _, _ = select.select([master], [], [], 0.2)
            if r:
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                out += chunk
        return until is None or until in out[start:]

    try:
        if not pump(b"# ", 30):
            raise Fail("the ssh session's shell prompt never came")
        start = 0
        for keys, wait in steps:
            start = len(out)   # what a step waits for must come after its keys
            os.write(master, keys)
            if wait is not None and not pump(wait, 30, start):
                raise Fail(f"after typing {keys!r}: no {wait!r} on the terminal within 30 s")
            pump(None, 0.5)
        pump(("\n" + marker).encode(), max(1.0, t_end - time.monotonic()), start)
        os.write(master, b"exit\r")
        try:
            p.wait(timeout=20)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
        pump(None, 0.5)
    finally:
        if p is not None and p.poll() is None:
            p.kill()
            p.wait()
        os.close(master)
    return out.decode("utf-8", "replace").replace("\r", "")


def stage_nano(work, results, port):
    """b: nano under the harness's terminal, over ssh."""
    note = "/root/ports-note.txt"
    line = "written by nano under a pty"
    out = pty_keys(work, port, [
        (f"nano {note}\r".encode(), b"GNU nano"),
        (line.encode() + b"\r", None),
        (b"\x0f", b"Write to File"),      # ^O
        (b"\r", b"Wrote 2 lines"),        # Enter: the name nano offers
        (b"\x18", b"# "),                 # ^X, nothing unsaved: the shell's prompt again, before typing on
        (f"cat {note}; echo nano-done=$?\r".encode(), None),
    ], "nano-done=")
    with open(os.path.join(work, "nano-session.txt"), "w") as f:   # the terminal's bytes, for a failure
        f.write(out)
    need(out, r"GNU nano 9\.3", "nano's title bar on the terminal")
    need(out, rf"^{re.escape(line)}$", "the file nano wrote, read back")
    need(out, r"^nano-done=0$", "cat of the file nano wrote")
    rc, back = ssh_run(work, port, True, f"cat {note}")
    if rc != 0 or back.strip() != line:
        raise Fail(f"{note}: status {rc}, contents {back!r}; expected {line!r}")
    results.append(f"b. nano under ssh -tt (xterm-256color): drew its title bar, wrote {note} with ^O, left with ^X; "
                   f"the file holds {line!r}")


def stage_curl(b, results, www, server, untrusted):
    """c: curl over HTTPS, and a certificate it must refuse."""
    body = os.urandom(48).hex() + "\n"
    with open(os.path.join(www, "hello.txt"), "w") as f:
        f.write(body)
    out = b.status("pkg install curl", "inst")
    need(out, r"^inst=0$", "pkg install curl")
    need(out, r"^pkg: installing curl-8\.23\.0 \(\d+ files?\)$", "curl installed")
    out = b.status(f"curl -fsS https://10.0.2.2:{server.port}/hello.txt -o /tmp/hello.txt && cat /tmp/hello.txt",
                   "get")
    need(out, r"^get=0$", "curl -fsS over HTTPS from the harness")
    need(out, rf"^{body.strip()}$", "the served file's bytes")
    if "/hello.txt" not in server.paths():
        raise Fail(f"the server saw {server.paths()}; curl did not fetch /hello.txt from it")
    out = b.status(f"curl -fsS https://10.0.2.2:{untrusted.port}/hello.txt -o /tmp/bad.txt", "bad")
    need(out, r"^bad=60$", "curl refusing a certificate another CA signed (exit 60)")
    if untrusted.requests:
        raise Fail(f"the untrusted server received {untrusted.paths()}; nothing should reach it")
    out = b.run("curl --version | head -n 1")
    ver = need(out, r"^(curl 8\.23\.0 .*)$", "curl --version").group(1)
    results.append(f"c. pkg install curl; curl -fsS over HTTPS fetched the served file byte for byte; a certificate "
                   f"from another CA refused (exit 60, no request reached that server); {ver!r}")


def host_git(*argv, cwd=None):
    env = dict(os.environ, GIT_AUTHOR_NAME="ports test", GIT_AUTHOR_EMAIL="ports@test.invalid",
               GIT_COMMITTER_NAME="ports test", GIT_COMMITTER_EMAIL="ports@test.invalid",
               GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
    r = subprocess.run(["git"] + list(argv), cwd=cwd, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        raise Fail(f"host git {' '.join(argv)}: {r.stderr.strip()[-400:]}")
    return r.stdout


def served_repo(work, www):
    """A repository of two commits, made on the host and served from www as
    files (git's dumb HTTP protocol: info/refs and the objects). Its
    README's contents and its head commit."""
    src = os.path.join(work, "gitsrc")
    host_git("init", "-q", "-b", "main", src)
    body = "made by the ports test " + os.urandom(8).hex()
    with open(os.path.join(src, "README"), "w") as f:
        f.write(body + "\n")
    host_git("add", "README", cwd=src)
    host_git("commit", "-q", "-m", "first", cwd=src)
    with open(os.path.join(src, "second.txt"), "w") as f:
        f.write("second\n")
    host_git("add", "second.txt", cwd=src)
    host_git("commit", "-q", "-m", "second", cwd=src)
    bare = os.path.join(www, "repo.git")
    host_git("clone", "-q", "--bare", src, bare)
    host_git("update-server-info", cwd=bare)
    return body, host_git("rev-parse", "HEAD", cwd=src).strip()


def stage_git(b, results, work, www, server):
    """g: git clone over HTTPS, a commit, fsck."""
    body, head = served_repo(work, www)
    out = b.status("pkg install git", "inst")
    need(out, r"^inst=0$", "pkg install git")
    need(out, r"^pkg: installing git-2\.56\.1 \(\d+ files?\)$", "git installed")
    out = b.status(f"git clone -q https://10.0.2.2:{server.port}/repo.git /root/clone && cat /root/clone/README && "
                   "git -C /root/clone rev-parse HEAD && git -C /root/clone log --oneline | wc -l", "clone")
    need(out, r"^clone=0$", "git clone over HTTPS")
    need(out, rf"^{re.escape(body)}$", "the clone's README")
    need(out, rf"^{head}$", "the clone's head, the served repository's")
    need(out, r"^\s*2$", "two commits in the clone")
    if not any(p.startswith("/repo.git/") for p in server.paths()):
        raise Fail(f"the server saw {server.paths()}; git did not fetch /repo.git from it")
    out = b.status("cd /root/clone && echo 'third, made on CosmoOS' > third.txt && git add third.txt && "
                   "git -c user.name=cosmo -c user.email=cosmo@test.invalid commit -q -m third && "
                   "git log --oneline | wc -l && git --no-pager log -1 --format=%s && git fsck --no-progress && cd /",
                   "commit")
    need(out, r"^commit=0$", "git add, commit and fsck in the clone")
    need(out, r"^\s*3$", "three commits after the commit")
    need(out, r"^third$", "the new commit's subject")
    out = b.run("git --version")
    ver = need(out, r"^(git version 2\.56\.1)$", "git --version").group(1)
    results.append(f"g. pkg install git; git clone over HTTPS (dumb protocol) gave the README and head {head[:12]} "
                   f"(2 commits); a commit made the third; git fsck clean; {ver!r}")


def stage_sqlite(b, results):
    """q: the sqlite3 command, a file two processes use."""
    # Refused first: the record of a package that is made up for this says that it owns the program.
    db = "/var/db/pkg/installed"
    out = b.status(f"mkdir {db}/squatter && sed 's,^name: curl$,name: squatter,;s,^file: usr/bin/curl ,"
                   f"file: usr/bin/sqlite3 ,' {db}/curl/MANIFEST > {db}/squatter/MANIFEST && pkg install sqlite", "taken")
    need(out, r"^taken=[1-9]\d*$", "a file that another package owns")
    need(out, r"^pkg: sqlite: /usr/bin/sqlite3 is owned by squatter$", "who owns it")
    out = b.status(f"rm -r {db}/squatter; pkg install sqlite", "inst")
    need(out, r"^inst=0$", "pkg install sqlite")
    need(out, r"^pkg: installing sqlite-3\.55\.0 \(1 files?\)$", "sqlite installed")
    sql = "sqlite3 -list -noheader /root/t.db"   # on a terminal it draws tables
    out = b.status(f"{sql} \"PRAGMA journal_mode=wal; CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT); "
                   "CREATE INDEX tb ON t(b); CREATE VIRTUAL TABLE f USING fts5(body); BEGIN; "
                   "INSERT INTO t(b) SELECT 'row ' || value FROM generate_series(1,10000); "
                   "INSERT INTO f SELECT b FROM t; COMMIT;\"", "write")
    need(out, r"^write=0$", "a table, an index, a full-text table and 10000 rows")
    need(out, r"^wal$", "write-ahead logging")
    out = b.status(f"{sql} \"SELECT count(*) || ' ' || sum(a) FROM t; SELECT a FROM t WHERE b='row 4711'; "
                   "SELECT count(*) || ' found' FROM f WHERE f MATCH '4711'; PRAGMA integrity_check;\"", "read")
    need(out, r"^read=0$", "a second process on the same file")
    need(out, r"^10000 50005000$", "every row")
    need(out, r"^4711$", "the index")
    need(out, r"^1 found$", "the full-text table")
    need(out, r"^ok$", "integrity_check")
    results.append("q. pkg install sqlite, refused while another package owns its file: 10000 rows, an index and a "
                   "full-text table in write-ahead-log mode, read back by a second process; integrity_check ok")


def stage_valkey(b, results):
    """v: the Valkey server as a service, and across a restart."""
    out = b.status("pkg install valkey", "inst")
    need(out, r"^inst=0$", "pkg install valkey")
    need(out, r"^pkg: installing valkey-9\.2\.2 \(6 files?\)$", "valkey installed")
    ready = "for i in $(seq 1 60); do valkey-cli ping 2>/dev/null | grep -q PONG && break; sleep 1; done; valkey-cli ping"
    out = b.status(f"cp /usr/share/svc/valkey /etc/svc/ && svc start valkey && {{ {ready}; }}", "up")
    need(out, r"^up=0$", "svc start valkey")
    need(out, r"^PONG$", "valkey-cli ping")
    cli = "valkey-cli --raw"   # on a terminal it adds each value's type
    out = b.status(f"{cli} set kept yes && {cli} incrby count 41 && {cli} incr count && "
                   f"{cli} eval 'return redis.call(\"get\", KEYS[1]) .. \"!\"' 1 kept && "
                   "grep '^Privs:' /proc/$(pidof valkey-server)/status", "use")
    need(out, r"^use=0$", "values set and read")
    need(out, r"^42$", "a counter")
    need(out, r"^yes!$", "a Lua script")
    need(out, r"^Privs:\s*none$", "the server's privileges: none")
    out = b.status("valkey-benchmark -q -n 2000 -c 20 -t set,get,lpush", "bench")
    need(out, r"^bench=0$", "valkey-benchmark")
    rates = re.findall(r"(SET|GET|LPUSH): ([0-9.]+) requests per second", out)
    if len(rates) != 3:
        raise Fail(f"valkey-benchmark named {rates}; expected SET, GET and LPUSH")
    out = b.status(f"svc stop valkey && svc start valkey && {{ {ready}; }} && {cli} get kept && {cli} get count",
                   "again")
    need(out, r"^again=0$", "valkey stopped and started")
    need(out, r"^yes$", "the value it was given before the restart")
    need(out, r"^42$", "and the counter")
    out = b.status("svc stop valkey && rm /etc/svc/valkey", "down")
    need(out, r"^down=0$", "svc stop valkey")
    results.append("v. pkg install valkey: a service without privileges; " +
                   ", ".join(f"{n} {float(v):.0f}/s" for n, v in rates) +
                   " with 20 clients; its values kept over a restart")


def stage_openssl(b, results, server):
    """o: the openssl command."""
    out = b.status("pkg install openssl", "inst")
    need(out, r"^inst=0$", "pkg install openssl")
    need(out, r"^pkg: installing openssl-3\.5\.10 \(2 files?\)$", "openssl installed")
    out = b.status("cd /tmp && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 "
                   "-subj /CN=made.test -keyout o.key -out o.crt 2>/dev/null && openssl verify -CAfile o.crt o.crt && "
                   "openssl x509 -in o.crt -noout -subject", "cert")
    need(out, r"^cert=0$", "a key and a certificate made")
    need(out, r"^o\.crt: OK$", "openssl verify")
    need(out, r"^subject=CN ?= ?made\.test$", "the certificate's subject")
    out = b.status(f"openssl s_client -connect 10.0.2.2:{server.port} -verify_return_error -brief </dev/null", "tls")
    need(out, r"^Verification: OK$", "openssl s_client trusting the system's authorities")
    results.append("o. pkg install openssl: a key and a certificate made and verified; s_client trusts the system's bundle")


def stage_python(b, results, www, server, untrusted):
    """y: the interpreter and its library, tests/pyport/check.py."""
    import hashlib
    shutil.copy(os.path.join(ROOT, "tests", "pyport", "check.py"), www)
    with open(os.path.join(www, "hello.txt"), "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    out = b.status("pkg install python", "inst")
    need(out, r"^inst=0$", "pkg install python")
    count = need(out, r"^pkg: installing python-3\.14\.8 \((\d+) files?\)$", "python installed").group(1)
    urls = f"https://10.0.2.2:{server.port}/hello.txt https://10.0.2.2:{untrusted.port}/hello.txt"
    out = b.status(f"curl -fsS https://10.0.2.2:{server.port}/check.py -o /tmp/check.py && python3 /tmp/check.py {urls}",
                   "py")
    need(out, r"^py=0$", "check.py as root")
    ver = need(out, r"^python: (3\.14\.8 \S+ \S+)$", "its versions").group(1)
    need(out, rf"^https: {digest}$", "the served file over HTTPS")
    for part in ("files", "programs", "threads", "processes", "network", "tls"):
        need(out, rf"^{part} ok$", f"check.py: {part}")
    if untrusted.requests:
        raise Fail(f"the untrusted server received {untrusted.paths()} from Python")
    need(b.status("echo 'plain:x:1000:1000::/tmp:/bin/sh' >> /etc/passwd", "add"), r"^add=0$", "a user who isn't root")
    out = b.status(f"su plain -c 'cd /tmp && python3 -v -c \"import json, http.client\" 2>&1 | "
                   f"grep -c \"^# could not\\|^# wrote\"'; python3 -c 'print(6 * 7)' | cat", "user")
    need(out, r"^0$", "modules compiled already: an ordinary user's start writes none")
    need(out, r"^42$", "python3 -c")
    results.append(f"y. pkg install python ({count} files; {ver}): files, SQLite, programs, threads, processes, 50 asyncio "
                   "clients, HTTPS; a certificate from another CA refused")


def stage_perl(b, results, www, server):
    """l: the interpreter and its library, tests/perlport/check.pl."""
    shutil.copy(os.path.join(ROOT, "tests", "perlport", "check.pl"), www)
    out = b.status("pkg install perl", "inst")
    need(out, r"^inst=0$", "pkg install perl")
    count = need(out, r"^pkg: installing perl-5\.40\.2 \((\d+) files?\)$", "perl installed").group(1)
    out = b.status(f"curl -fsS https://10.0.2.2:{server.port}/check.pl -o /tmp/check.pl && perl /tmp/check.pl", "pl")
    need(out, r"^pl=0$", "check.pl")
    need(out, r"^perl: 5\.40\.2$", "its version")
    for part in ("text", "files", "processes", "network"):
        need(out, rf"^{part} ok$", f"check.pl: {part}")
    out = b.status("cd /tmp && printf 'use Test::More tests => 2; ok(1); is(6 * 7, 42);\\n' > two.t && prove --nocolor two.t && "
                   "perl -MConfig -e 'print qq($Config{cc} $Config{ar}\\n)'", "prove")
    need(out, r"^prove=0$", "prove")
    need(out, r"^All tests successful\.$", "prove's word")
    need(out, r"^cc ar$", "the compiler perl names")
    results.append(f"l. pkg install perl ({count} files): text, files, processes, a server and 20 clients; prove")


def stage_tmux(work, b, results, port):
    """u: a tmux session left and found again over ssh."""
    out = b.status("pkg install tmux", "inst")
    need(out, r"^inst=0$", "pkg install tmux")
    need(out, r"^pkg: installing tmux-3\.8\.1 \(1 files?\)$", "tmux installed")
    first = pty_keys(work, port, [
        (b"tmux new -s work\r", b"[work]"),                       # the status line
        (b"echo in-$((40+2)) $TERM\r", b"in-42 tmux-256color"),
        (b"\x02d", b"[detached (from session work)]"),            # ^B d
        (b"tmux ls; echo tmux-left=$?\r", None),
    ], "tmux-left=")
    need(first, r"^work: 1 windows", "tmux ls after the detach")
    need(first, r"^tmux-left=0$", "a session left running")
    second = pty_keys(work, port, [
        (b"tmux attach -t work\r", b"in-42"),                     # drawn again from the server's copy
        (b"exit\r", b"[exited]"),
        # The client says so as soon as its session is gone. The server ends when it has seen the client off, and answers a
        # `tmux ls` that comes in between with an empty list: it has ten seconds to be gone.
        (b"for i in 1 2 3 4 5 6 7 8 9 10; do tmux ls || break; sleep 1; done; tmux ls; echo tmux-gone=$?\r", None),
    ], "tmux-gone=")
    with open(os.path.join(work, "tmux-session.txt"), "w") as f:
        f.write(first + "\n----\n" + second)
    need(second, r"^tmux-gone=1$", "no server once its last session has ended")
    if re.search(r"^work: ", second[second.index("[exited]"):], re.M):
        raise Fail("tmux still lists the session whose shell has exited")
    results.append("u. pkg install tmux: a session started over ssh, detached, and attached again from a second connection "
                   "with its window as it was")


def banner(port):
    """The first line an ssh server sends on the forwarded port."""
    import socket
    with socket.create_connection(("127.0.0.1", port), timeout=30) as c:
        c.settimeout(30)
        data = b""
        while b"\n" not in data:
            chunk = c.recv(256)
            if not chunk:
                break
            data += chunk
    return data.split(b"\n", 1)[0].decode("ascii", "replace").strip()


def stage_openssh(work, b, results, port):
    """s: sshd in dropbear's place, a key login, scp both ways; the target's own clients."""
    before = banner(port)
    if not before.startswith("SSH-2.0-dropbear"):
        raise Fail(f"port 22 before sshd: {before!r}, expected dropbear's banner")
    out = b.status("pkg install openssh-server", "inst")
    need(out, r"^inst=0$", "pkg install openssh-server")
    need(out, r"^pkg: installing openssh-client-10\.6 \(\d+ files?\)$", "openssh-client installed, the dependency")
    need(out, r"^pkg: installing openssh-server-10\.6 \(\d+ files?\)$", "openssh-server installed")
    out = b.status("svc start sshd", "start")
    need(out, r"^start=0$", "svc start sshd")
    t0, now = time.monotonic(), ""
    while time.monotonic() - t0 < 120:   # its host key is made first
        try:
            now = banner(port)
        except OSError as e:
            now = f"({e})"
        if now.startswith("SSH-2.0-OpenSSH_10.6"):
            break
        time.sleep(2)
    else:
        log = b.run("cat /var/log/svc/sshd")
        raise Fail(f"port 22 after svc start sshd: {now!r}, expected OpenSSH 10.6's banner; its log:\n{log[-1500:]}")
    os.unlink(os.path.join(work, "known_hosts"))   # a new server, a new host key
    waited = ssh_wait(work, port, strict=False)
    rc, out = ssh_run(work, port, True, "uname -s; id -u; echo sshd-ok")
    if rc != 0 or not re.search(r"^sshd-ok$", out, re.M) or not re.search(r"^0$", out, re.M):
        raise Fail(f"ssh to sshd: status {rc}, output {out!r}")
    # No forwarding, as dropbear (ports/dropbear/localoptions.h): a stdio
    # forward to the target's own port 22 is refused, where an allowed one
    # would bring back sshd's banner. LogLevel INFO, so the refusal is seen.
    fwd = [("LogLevel=INFO" if a == "LogLevel=ERROR" else a) for a in ssh_base(work, port, True)]
    # An allowed forward stays open (sshd waits for the client's version), so
    # a timeout is a failure too, with what came through it.
    try:
        p = subprocess.run(fwd[:-1] + ["-W", "127.0.0.1:22", fwd[-1]], stdin=subprocess.DEVNULL,
                           capture_output=True, timeout=60)
        rc, said = p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        rc, said = "none: still open after 60 s", (e.stdout or b"") + (e.stderr or b"")
    said = said.decode(errors="replace")
    if rc == 0 or "SSH-2.0-" in said or "administratively prohibited" not in said:
        raise Fail(f"ssh -W 127.0.0.1:22 through sshd: status {rc}, output {said.strip()[-400:]!r}; "
                   f"expected the forward refused (administratively prohibited)")
    up =os.path.join(work, "scp-up.bin")
    with open(up, "wb") as f:
        f.write(os.urandom(200000))
    rc, out = xfer(xfer_base("scp", work, port) + [up, "root@127.0.0.1:/root/scp-up.bin"])
    if rc != 0:
        raise Fail(f"scp to the target: status {rc}: {out.strip()[-400:]}")
    down = os.path.join(work, "scp-down.bin")
    rc, out = xfer(xfer_base("scp", work, port) + ["root@127.0.0.1:/root/scp-up.bin", down])
    if rc != 0:
        raise Fail(f"scp from the target: status {rc}: {out.strip()[-400:]}")
    if open(down, "rb").read() != open(up, "rb").read():
        raise Fail("scp: the file that came back differs from the one sent")
    # The target's own clients: ssh-keygen makes a key, ssh -V runs, and ssh
    # and scp reach the target's own sshd over loopback, both ends on this
    # system. Each in a 90 s timeout, so a session that does not end (backlog
    # NET-25: the command's output, then neither sshd-session nor ssh exited;
    # CI run 44620425095, AArch64) fails here as 124 rather than at the
    # command's budget. A bare `scp` is dropbear's and needs a dbclient the
    # base system does not have (backlog USR-12): /usr/bin/scp is OpenSSH's.
    out = b.status("rm -f /root/ports-key /root/ports-key.pub && "
                   "ssh-keygen -q -t ed25519 -N '' -f /root/ports-key && "
                   "ssh-keygen -l -f /root/ports-key.pub && ssh -V 2>&1", "own")
    need(out, r"^own=0$", "the target's ssh-keygen and ssh -V")
    need(out, r"^256 SHA256:\S+ .* \(ED25519\)$", "the target's ssh-keygen made an Ed25519 key")
    need(out, r"^OpenSSH_10\.6", "the target's ssh runs")
    loop = ("-i /root/ports-key -o BatchMode=yes -o StrictHostKeyChecking=no "
            "-o UserKnownHostsFile=/dev/null -o LogLevel=ERROR")
    out = b.status("mkdir -p /root/.ssh && cat /root/ports-key.pub >> /root/.ssh/authorized_keys", "auth")
    need(out, r"^auth=0$", "the target's own key authorized")
    out = b.status(f"timeout 90 ssh {loop} root@127.0.0.1 'echo loop-ok; id -u'", "loopssh")
    need(out, r"^loopssh=0$", "the target's ssh to its own sshd ends (NET-25)")
    need(out, r"^loop-ok$", "the target's ssh to its own sshd ran the command")
    out = b.status("dd if=/dev/urandom of=/root/loop-up.bin bs=1000 count=200 2>/dev/null && "
                   f"timeout 90 /usr/bin/scp {loop} /root/loop-up.bin root@127.0.0.1:/root/loop-there.bin && "
                   f"timeout 90 /usr/bin/scp {loop} root@127.0.0.1:/root/loop-there.bin /root/loop-back.bin && "
                   "cmp /root/loop-up.bin /root/loop-back.bin && rm -f /root/loop-*.bin", "loopscp")
    need(out, r"^loopscp=0$", "the target's scp of 200000 bytes to its own sshd and back, byte for byte (NET-25)")
    results.append(f"s. pkg install openssh-server (openssh-client with it); svc start sshd: port 22 went from "
                   f"{before!r} to {now!r}; a key login ({waited:.1f} s), root; ssh -W refused; scp of 200000 bytes there and back "
                   f"byte for byte; the target's own ssh-keygen and ssh -V; the target's ssh and scp (200000 bytes both ways) "
                   f"to its own sshd over loopback")


def host_rsyncs():
    """Each rsync this host has, with what it calls itself: (path, "rsync 3.5.1") or (path, "openrsync")."""
    found, seen = [], set()
    for path in (shutil.which("rsync"), "/opt/homebrew/bin/rsync", "/usr/local/bin/rsync", "/usr/bin/rsync"):
        if not path or not os.path.exists(path) or os.path.realpath(path) in seen:
            continue
        seen.add(os.path.realpath(path))
        said = subprocess.run([path, "--version"], stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
        said = (said.stdout + said.stderr).decode(errors="replace")
        version = re.search(r"version (\d[\w.]*)", said.split("\n")[0])
        found.append((path, "openrsync" if "openrsync" in said else f"rsync {version.group(1) if version else '?'}"))
    return found


def tree_of(d):
    """Every name under d, with what it is: a link's target, a folder's mode, a file's mode, time and bytes."""
    found = {}
    for top, dirs, files in os.walk(d):
        for n in dirs + files:
            q = os.path.join(top, n)
            k = os.path.relpath(q, d)
            if os.path.islink(q):
                found[k] = ("link", os.readlink(q))
            elif os.path.isdir(q):
                found[k] = ("folder", os.stat(q).st_mode)
            else:
                found[k] = ("file", os.stat(q).st_mode, int(os.stat(q).st_mtime), open(q, "rb").read())
    return found


def ceessh_rsync(work, b, port, until):
    """ceesshd's own rsync, with each rsync of the host: a tree there and back three times. Returns the clients' names.
    Then the same in a login for one folder (ceessh_one_folder).

    The server walks a path one directory at a time, each opened with O_PATH (CeeSafe's library, where there is no
    openat2): the Linux personality refused that flag until 2026-12-26, and the upload ended at `/`."""
    tools = host_rsyncs()
    if not tools:
        raise Fail("ceessh's rsync: this host has no rsync to copy with (ci/Dockerfile has one; "
                   "docs/guide/installing.md)")
    out = b.status("printf 'Subsystem rsync internal-rsync\\n' >> /etc/ssh/ceesshd_config; "
                   "svc stop ceesshd; svc start ceesshd", "crs")
    need(out, r"^crs=0$", "svc start ceesshd with its rsync on")
    until("SSH-2.0-OpenSSH.compatible_ceessh_", "a restart with rsync on")
    ssh_wait(work, port, strict=True)
    remote = shlex.join(ssh_base(work, port, True)[:-1])
    for at, (tool, who) in enumerate(tools):

        def rs(*args):
            p = subprocess.run([tool, "-e", remote, *args], stdin=subprocess.DEVNULL, capture_output=True, timeout=240)
            if p.returncode != 0:
                raise Fail(f"{who} {' '.join(args)}: status {p.returncode}: "
                           f"{(p.stdout + p.stderr).decode(errors='replace')[-900:]}")
            return p.stdout.decode(errors="replace")

        src, there = os.path.join(work, f"rs-{at}"), f"root@127.0.0.1:/root/rs-{at}/"
        for i in range(60):
            os.makedirs(os.path.join(src, f"d{i % 7}", "deep"), exist_ok=True)
            with open(os.path.join(src, f"d{i % 7}", "deep" if i % 2 else ".", f"f{i}"), "wb") as f:
                f.write(os.urandom(i * 91))
        with open(os.path.join(src, "big"), "wb") as f:
            f.write(os.urandom(3000000))
        os.chmod(os.path.join(src, "d1", "f8"), 0o600)
        os.symlink("d1/f8", os.path.join(src, "link"))

        def both(n, *args):
            rs("-a", *args, src + "/", there)
            back = os.path.join(work, f"rs-{at}-{n}")
            rs("-a", there, back + "/")
            a, z = tree_of(src), tree_of(back)
            if a != z:
                raise Fail(f"{who}, round {n}: what came back is not what was sent: "
                           f"{sorted(k for k in a.keys() | z.keys() if a.get(k) != z.get(k))[:9]}")
            # Nothing is left to do, by the files' sums too.
            left = rs("-a", "-n", "-i", "-c", "--delete", src + "/", there)
            if left.strip():
                raise Fail(f"{who}, round {n}: still to do after the copy: {left[-400:]!r}")

        both(1)
        with open(os.path.join(src, "big"), "r+b") as f:
            f.seek(1234567)
            f.write(b"changed")
        os.remove(os.path.join(src, "d2", "deep", "f9"))
        shutil.rmtree(os.path.join(src, "d3"))
        with open(os.path.join(src, "new"), "wb") as f:
            f.write(b"new" * 5000)
        both(2, "--delete")
        with open(os.path.join(src, "big"), "ab") as f:
            f.write(b"more " * 40000)
        both(3, "-z")
        out = b.status(f"test ! -e /root/rs-{at}/d3 && test -f /root/rs-{at}/new && rm -r /root/rs-{at}", "crm")
        need(out, r"^crm=0$", f"what --delete took is gone there, and the tree removed ({who})")
    ceessh_one_folder(work, b, port, tools)
    return " and ".join(who for _, who in tools)


def ceessh_one_folder(work, b, port, tools):
    """A key whose authorized_keys line gives it ceesshd's own rsync in one folder, and nothing else.

    The folder is `/` for that login: a tree goes there and comes back, and the way out of it, by `..` and by a link, is
    refused both ways, as are a command and sftp. ceessh keeps to the folder with the same walk as ceessh_rsync's."""
    key = os.path.join(work, "id_folder")
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "one-folder", "-f", key], check=True)
    with open(key + ".pub") as f:
        pub = f.read().strip()
    out = b.status("mkdir -p /root/one/sub /root/outside && echo kept > /root/outside/secret && "
                   "ln -s /root/outside /root/one/way-out && "
                   f"echo 'command=\"internal-rsync -d /root/one\",restrict {pub}' >> /root/.ssh/authorized_keys", "cone")
    need(out, r"^cone=0$", "a folder and a key for it alone")
    remote = shlex.join(ssh_base(work, port, True, "id_folder")[:-1])
    src = os.path.join(work, "one")
    os.makedirs(os.path.join(src, "deep"))
    for name, n in (("a", 5), (os.path.join("deep", "b"), 150000)):
        with open(os.path.join(src, name), "wb") as f:
            f.write(os.urandom(n))

    def rs(tool, *args):
        p = subprocess.run([tool, "-e", remote, "-a", *args], stdin=subprocess.DEVNULL, capture_output=True, timeout=240)
        return p.returncode, (p.stdout + p.stderr).decode(errors="replace")

    for at, (tool, who) in enumerate(tools):
        back = os.path.join(work, f"one-back-{at}")
        for args in ((src + "/", f"root@127.0.0.1:/in-{at}/"), (f"root@127.0.0.1:/in-{at}/", back + "/")):
            rc, said = rs(tool, *args)
            if rc != 0:
                raise Fail(f"one folder, {who} {' '.join(args)}: status {rc}: {said[-900:]}")
        if tree_of(src) != tree_of(back):
            raise Fail(f"one folder, {who}: what came back is not what was sent")
        for n, out_of in enumerate(("/way-out/", "/../outside/")):
            got = os.path.join(work, f"one-out-{at}-{n}")
            rc, said = rs(tool, f"root@127.0.0.1:{out_of}", got + "/")
            if rc == 0 or os.path.exists(os.path.join(got, "secret")):
                raise Fail(f"one folder, {who}: a download from {out_of} was not refused: status {rc}: {said[-400:]}")
            rc, said = rs(tool, src + "/", f"root@127.0.0.1:{out_of}")
            if rc == 0:
                raise Fail(f"one folder, {who}: an upload to {out_of} was not refused: {said[-400:]}")
        out = b.status(f"test -f /root/one/in-{at}/deep/b && test \"$(ls /root/outside)\" = secret && "
                       "test \"$(cat /root/outside/secret)\" = kept", "cin")
        need(out, r"^cin=0$", f"the tree is in the folder, and nothing outside it changed ({who})")
    rc, said = ssh_run(work, port, True, "echo one-folder-shell", key="id_folder")
    if rc == 0 or re.search(r"^one-folder-shell$", said, re.M):
        raise Fail(f"one folder: a command was not refused: status {rc}, {said[-300:]!r}")
    batch = os.path.join(work, "one.batch")
    with open(batch, "w") as f:
        f.write("ls /\n")
    rc, said = xfer(xfer_base("sftp", work, port, "id_folder") + ["-b", batch, "root@127.0.0.1"])
    if rc == 0:
        raise Fail(f"one folder: sftp was not refused: {said[-300:]!r}")
    out = b.status("rm -r /root/one /root/outside", "coff")
    need(out, r"^coff=0$", "the folder removed")


def stage_ceessh(work, b, results, port):
    """t: ceesshd in sshd's place, with its host key; a login, its status, a terminal, scp, sftp and rsync; and back."""
    out = b.status("pkg install ceessh", "cinst")
    need(out, r"^cinst=0$", "pkg install ceessh")
    need(out, r"^pkg: installing ceessh-0\.1\.10 \(\d+ files?\)$", "ceessh installed")
    out = b.status("svc start ceesshd", "cstart")
    need(out, r"^cstart=0$", "svc start ceesshd")

    def until(prefix, what):
        t0, now = time.monotonic(), ""
        while time.monotonic() - t0 < 60:
            try:
                now = banner(port)
            except OSError as e:
                now = f"({e})"
            if now.startswith(prefix):
                return now
            time.sleep(1)
        raise Fail(f"port 22 after {what}: {now!r}; the logs:\n"
                   f"{b.run('tail -n 20 /var/log/svc/ceesshd /var/log/svc/sshd')[-1500:]}")

    now = until("SSH-2.0-OpenSSH.compatible_ceessh_", "svc start ceesshd")
    # The host key is sshd's: a client that knows it is not asked again.
    waited = ssh_wait(work, port, strict=True)
    rc, out = ssh_run(work, port, True, "id -u; echo $SSH_CONNECTION | wc -w; echo err >&2; exit 7")
    if rc != 7 or out.split() != ["0", "4", "err"]:
        raise Fail(f"ssh to ceesshd: status {rc}, output {out!r}")
    # (What is typed is echoed, so the marker is split there.)
    text = pty_keys(work, port, [(b"tty; stty size; echo ceesshd-t''ty\r", None)], "ceesshd-tty")
    if not re.search(r"^/dev/\S+$", text, re.M) or f"\n{WIN_ROWS} {WIN_COLS}\n" not in text:
        raise Fail(f"a login shell on a terminal through ceesshd: {text[-600:]!r}")
    fwd = [("LogLevel=INFO" if a == "LogLevel=ERROR" else a) for a in ssh_base(work, port, True)]
    p = subprocess.run(fwd[:-1] + ["-W", "127.0.0.1:22", fwd[-1]], stdin=subprocess.DEVNULL, capture_output=True,
                       timeout=60)
    said = (p.stdout + p.stderr).decode(errors="replace")
    if p.returncode == 0 or "SSH-2.0-" in said or "administratively prohibited" not in said:
        raise Fail(f"ssh -W through ceesshd: status {p.returncode}, output {said.strip()[-400:]!r}")
    up, down = os.path.join(work, "cee-up.bin"), os.path.join(work, "cee-down.bin")
    with open(up, "wb") as f:
        f.write(os.urandom(2000000))
    for argv in ([up, "root@127.0.0.1:/root/cee.bin"], ["root@127.0.0.1:/root/cee.bin", down]):
        rc, out = xfer(xfer_base("scp", work, port) + argv)
        if rc != 0:
            raise Fail(f"scp through ceesshd ({argv[0]}): status {rc}: {out.strip()[-400:]}")
    if open(down, "rb").read() != open(up, "rb").read():
        raise Fail("scp through ceesshd: the file that came back differs from the one sent")
    # A dozen windows of 2 MB; the client's log has the server's adjustments of them.
    big = os.urandom(24000000)
    more = [("LogLevel=DEBUG2" if a == "LogLevel=ERROR" else a) for a in ssh_base(work, port, True)]
    p = subprocess.run(more + ["sha256sum"], input=big, capture_output=True, timeout=240)
    if p.returncode != 0 or p.stdout.decode(errors="replace").split()[:1] != [hashlib.sha256(big).hexdigest()]:
        raise Fail(f"24000000 bytes to a program through ceesshd: status {p.returncode}, output {p.stdout[-200:]!r}, "
                   f"{p.stderr[-400:]!r}")
    adjusts = [int(n) for n in re.findall(rb"rcvd adjust (\d+)", p.stderr)]
    # A reader that goes away, as in `ssh host 'cat big' | head`: the endless program ends, and the connection with it.
    p = subprocess.Popen(ssh_base(work, port, True) + ["cat /dev/zero; echo cat ended >/root/cee.cut"],
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        got = len(p.stdout.read(1000))
        t0 = time.monotonic()
        p.stdout.close()
        try:
            p.wait(60)
        except subprocess.TimeoutExpired:
            raise Fail("an endless program whose reader went away: ssh to ceesshd is still open after 60 s")
        cut = time.monotonic() - t0
        if got != 1000:
            raise Fail(f"cat /dev/zero through ceesshd: {got} bytes, {p.stderr.read()[-400:]!r}")
    finally:
        p.kill()
        p.wait()
    need(b.status("cat /root/cee.cut && rm /root/cee.cut", "ccut"), r"^cat ended$", "the endless program ended")
    batch = os.path.join(work, "cee-sftp")
    with open(batch, "w") as f:
        f.write("mkdir /root/cee.d\nrename /root/cee.bin /root/cee.d/moved\nchmod 600 /root/cee.d/moved\n"
                "symlink /root/cee.d/moved /root/cee.d/link\nls -l /root/cee.d\ndf /root\n"
                "rm /root/cee.d/link\nrm /root/cee.d/moved\nrmdir /root/cee.d\n")
    rc, out = xfer(xfer_base("sftp", work, port) + ["-b", batch, "root@127.0.0.1"])
    if rc != 0 or not re.search(r"-rw-------.* 2000000 .*moved", out):
        raise Fail(f"sftp through ceesshd: status {rc}: {out.strip()[-600:]}")
    # The target's own ssh to it, over loopback.
    loop = ("-i /root/ports-key -o BatchMode=yes -o StrictHostKeyChecking=no "
            "-o UserKnownHostsFile=/dev/null -o LogLevel=ERROR")
    out = b.status(f"timeout 90 ssh {loop} root@127.0.0.1 'echo cee-loop; id -u'", "cloop")
    need(out, r"^cloop=0$", "the target's ssh to its own ceesshd")
    need(out, r"^cee-loop$", "the target's ssh to its own ceesshd ran the command")
    copied = ceessh_rsync(work, b, port, until)
    # And back to dropbear.
    out = b.status("svc stop ceesshd && pkg remove ceessh && svc start dropbear", "cback")
    need(out, r"^cback=0$", "ceessh removed and dropbear started")
    until("SSH-2.0-dropbear", "svc start dropbear")
    results.append(f"t. pkg install ceessh; svc start ceesshd: port 22 answers {now!r} with sshd's host key; a key login "
                   f"({waited:.1f} s), an exit status, a login shell on a terminal; ssh -W refused; scp of 2000000 bytes there "
                   f"and back byte for byte; 24000000 bytes to a program, intact ({len(adjusts)} window adjustments, the "
                   f"largest {max(adjusts, default=0)}); an endless program ended {cut:.1f} s after its reader went away; "
                   f"sftp's mkdir, rename, chmod, symlink, ls, df and rm; the target's own ssh over "
                   f"loopback; its own rsync with {copied}: a tree there and back three times, the same; a key for one "
                   f"folder copies there and back, and is refused the way out, a command and sftp; removed, and "
                   f"dropbear back on port 22")


def stage_make(args, b, results, www, server):
    """m: GNU make, tests/makeport/check.sh's part `package`: a project, and zlib from its source."""
    for f in (os.path.join(ROOT, "tests", "makeport", "check.sh"), args.zlib_source):
        shutil.copy(f, www)
    zlib = os.path.basename(args.zlib_source)
    out = b.status("pkg install make && make --version", "minst")
    need(out, r"^minst=0$", "pkg install make")
    need(out, r"^GNU Make 4\.4\.1$", "make --version")
    t0 = time.monotonic()
    url = f"https://10.0.2.2:{server.port}"
    out = b.status(f"cd /tmp && curl -fsS -O {url}/check.sh && curl -fsS -O {url}/{zlib} && "
                   f"sh check.sh /tmp/makeport package /tmp/{zlib}", "mk")
    need(out, r"^mk=0$", "check.sh")
    for part in ("project", "zlib", "devices"):
        need(out, rf"^{part} ok$", f"check.sh: {part}")
    took = time.monotonic() - t0
    # /tmp is memory, and the steps after this one use it too.
    need(b.status(f"cd / && rm -rf /tmp/makeport /tmp/{zlib}", "mkrm"), r"^mkrm=0$", "the build's files removed")
    results.append(f"m. pkg install make: a project built with -j4, then only what changed; zlib built, its own test passed "
                   f"({took:.0f} s)")


# Sources of CosmoOS's for step e, with the flags that scripts/cee-gen.py gives each: the largest of the kernel's, one with
# floating point, a program's part and two more.
FREESTANDING = ["--profile", "freestanding"]
KERNEL = FREESTANDING + ["--no-float", "--kernel", "cosmoos"]
CEESAFE_SOURCES = {"kernel-services/network/tcp.cee": KERNEL, "kernel-services/network/netlink.cee": KERNEL,
                   "kernel/memory/swap.cee": KERNEL, "libc/src/fpconv.cee": FREESTANDING,
                   "userland/system/upgrade_parts.cee": FREESTANDING + ["--no-float"]}


def ceesafe_sources(work, out):
    """OUT, the archive that tests/ceesafeport/check.sh takes: work.cee, some of CosmoOS's sources, and `list`: for each the
    digest of the C that this machine's ceesafec, which built the system, makes of it."""
    lines = []
    d = os.path.join(work, "ceesafe")
    with tarfile.open(out, "w", format=tarfile.USTAR_FORMAT) as tar:
        tar.add(os.path.join(ROOT, "tests", "ceesafeport", "work.cee"), "work.cee")
        for i, (source, flags) in enumerate(CEESAFE_SOURCES.items()):
            made = os.path.join(d, str(i))
            subprocess.run([os.environ.get("CEESAFEC", "ceesafec"), "build", *flags, "--emit", "c", "-o", made, source],
                           cwd=ROOT, check=True)
            with open(os.path.join(made, "main.c"), "rb") as f:
                lines.append(" ".join([hashlib.sha256(f.read()).hexdigest(), source, *flags]) + "\n")
            tar.add(os.path.join(ROOT, source), source)
        info = tarfile.TarInfo("list")
        info.size = len("".join(lines))
        tar.addfile(info, io.BytesIO("".join(lines).encode()))


def stage_ceesafec(args, b, results, www, server):
    """e: ceesafec, tests/ceesafeport/check.sh: a program, the kernel's own sources, and the compiler from its C by the
    system's compiler."""
    shutil.copy(os.path.join(ROOT, "tests", "ceesafeport", "check.sh"), os.path.join(www, "ceesafec.sh"))
    shutil.copy(args.ceesafec_seed, www)
    ceesafe_sources(args.workdir, os.path.join(www, "cee.tar"))
    names = ["ceesafec.sh", os.path.basename(args.ceesafec_seed), "cee.tar"]
    out = b.status("pkg install ceesafec && ceesafec --version", "cinst")
    need(out, r"^cinst=0$", "pkg install ceesafec")
    version = need(out, r"^ceesafec (\d+\.\d+\.\d+)$", "ceesafec --version").group(1)
    b.per_command(1800)
    t0 = time.monotonic()
    # On the disk: /tmp is memory, with too little room for the compiler's C, 53 MB, and what is made of it.
    out = b.status("mkdir /root/cee && cd /root/cee && " +
                   " && ".join(f"curl -fsS -O https://10.0.2.2:{server.port}/{n}" for n in names) +
                   " && sh ./ceesafec.sh /root/cee/work " + " ".join("/root/cee/" + n for n in names[1:]), "cee")
    b.per_command(360)
    need(out, r"^cee=0$", "check.sh")
    for part in ("program", "kernel", "itself"):
        need(out, rf"^{part} ok$", f"check.sh: {part}")
    need(b.status("cd / && rm -rf /root/cee", "ceerm"), r"^ceerm=0$", "the build's files removed")
    results.append(f"e. pkg install ceesafec ({version}): a program with threads, a lock, a server and its clients, built with "
                   f"the system's cc, linked both ways, and stopped at an index past the end; a value used after its move "
                   f"refused; the C of {len(CEESAFE_SOURCES)} of CosmoOS's own sources the same as this machine's ceesafec "
                   f"makes; the compiler built from its C by the system's cc, which makes the same of them "
                   f"({time.monotonic() - t0:.0f} s)")


# The port of step p that says who built it, and three that end in other ways.
WHO_PORT = {
    "who/port": "name: who\nversion: 1.0-2\nsummary: says who built it\nbuild: build.sh\n"
                "staged: share/who/ 0600\nfile: share/doc/who/README README\n",
    "who/README": "Written by tests/boot/ports_test.py.\n",
    "who/build.sh": """mkdir -p "$STAGE$PREFIX/share/who"
cd "$STAGE$PREFIX/share/who"
id -un > user
priv > privileges
(cat /etc/pkg/build.key || true) > key 2>&1
(touch /etc/pkg/keys/mine.pub || true) > keys 2>&1
pwd > where
env | cut -d = -f 1 | sort | tr '\\n' ' ' > names
sleep 3600 > /dev/null 2>&1 &
""",
    "fails/port": "name: fails\nversion: 1\nsummary: x\nbuild: build.sh\nstaged: share/x 0644\n",
    "fails/build.sh": "false\necho went on\n",
    "short/port": "name: short\nversion: 1\nsummary: x\nbuild: build.sh\nstaged: share/x 0644\n",
    "short/build.sh": "true\n",
    "untested/port": "name: untested\nversion: 1\nsummary: x\nbuild: build.sh\ntest: test.sh\nfile: share/x port\n",
    "untested/build.sh": "true\n",
    "untested/test.sh": "exit 3\n",
    # A package at the root, of programs alone, with the test that runs them; what it needs is there as version 1.0.
    "rooted/port": "name: rooted\nversion: 1\nsummary: x\nprefix: /\nneeds: fortunes = 1.0.0\nprogram: usr/bin/rooted main.c\n"
                   "test: test.sh\nfile: etc/rooted.conf port\n",
    "rooted/main.c": "int main(void) { return 7; }\n",
    "rooted/test.sh": "code=0\n\"$STAGE$PREFIX/usr/bin/rooted\" || code=$?\n[ $code = 7 ]\necho \"rooted under $PREFIX ran\"\n",
    "unrun/port": "name: unrun\nversion: 1\nsummary: x\nneeds: fortunes = 1.0.1\nprogram: bin/unrun main.c\ntest: test.sh\n",
    "unrun/main.c": "int main(void) { return 0; }\n",
    "unrun/test.sh": "exit 3\n",
}


def stage_build(args, b, results, www, server):
    """p: packages built on the system from their recipes (docs/pkg/design.md, "Built on the system")."""
    zlib = args.zlib_source
    good = os.path.join(www, os.path.basename(zlib))
    with open(zlib, "rb") as f:
        data = f.read()
    with open(good, "wb") as f:   # the archive with its last byte another
        f.write(data[:-1] + bytes([data[-1] ^ 1]))
    with tarfile.open(os.path.join(www, "who.tar"), "w") as tar:
        for name, text in WHO_PORT.items():
            info = tarfile.TarInfo(name)
            info.size = len(text)
            tar.addfile(info, io.BytesIO(text.encode()))
    built = "/var/lib/pkg/built"

    out = b.status("pkg install ports && ls /usr/share/ports", "ptree")
    need(out, r"^ptree=0$", "pkg install ports")
    out = b.status("pkg build hello", "nokey")
    need(out, r"^pkg build: no key to sign with: run 'pkg keygen' once$", "pkg build without a key")
    need(out, r"^nokey=1$", "pkg build without a key")
    out = b.status("pkg keygen && ls -l /etc/pkg/build.key && ! pkg keygen", "keygen")
    need(out, r"^keygen=0$", "pkg keygen, and its refusal to make another")
    need(out, r"^-rw-------\s", "the key's mode")

    out = b.status(f"pkg build hello && pkg install {built}/hello-1.1.cpk && hello", "phello")
    need(out, r"^phello=0$", "pkg build hello, installed")
    need(out, r"^hello, world \(hello 1\.1\)$", "hello as it was built here")
    out = b.status("pkg build fortune", "early")
    need(out, r"^early=1$", "pkg build fortune without fortunes")
    need(out, r"^pkg build: fortune: not installed: fortunes>=1\.0 \(pkg install them first\)$", "what fortune needs")
    out = b.status(f"pkg build fortunes && pkg install {built}/fortunes-1.0.cpk && pkg build fortune && "
                   f"pkg install {built}/fortune-1.0.cpk && fortune | grep -c . && pkg build libdemo && "
                   f"pkg install {built}/libdemo-1.0.cpk && pkg verify", "pfortune")
    need(out, r"^pfortune=0$", "the fortunes, fortune and libdemo")
    need(out, r"^1$", "a fortune")

    # A library from its source archive, by a copy of its recipe that names this harness's server.
    out = b.status("pkg install make && mkdir -p /root/ports && cp -r /usr/share/ports/zlib /root/ports/ && "
                   f"sed -i 's,https://zlib.net/,https://10.0.2.2:{server.port}/,' /root/ports/zlib/port && "
                   "pkg build /root/ports/zlib", "tampered")
    need(out, r"^tampered=1$", "a source that is another's")
    need(out, r"^pkg build: zlib: \S+ is not the one that the recipe names: ", "why it was refused")
    if "zlib: build.sh" in out:
        raise Fail("the build ran with a source that is not the recipe's")
    need(b.run("ls /var/lib/pkg/sources | wc -l"), r"^0$", "nothing kept of it")
    with open(good, "wb") as f:
        f.write(data)
    b.per_command(1200)
    out = b.status(f"pkg build /root/ports/zlib && pkg install {built}/zlib-1.4.cpk && pkg info zlib", "pzlib")
    need(out, r"^pzlib=0$", "zlib, built and installed")
    need(out, r"zlib 64-bit test OK", "zlib's own test")
    b.per_command(360)
    out = b.status("printf '#include <stdio.h>\\n#include <zlib.h>\\nint main(void){char a[99]={0},b[99],c[99];uLong n=99,m=99;"
                   "return compress((Bytef*)b,&n,(Bytef*)a,99)||uncompress((Bytef*)c,&m,(Bytef*)b,n)||m!=99||n>30?1:"
                   "printf(\"zlib %%s\\\\n\",zlibVersion())<0;}\\n' > /root/z.c && cc -o /root/z /root/z.c -lz && /root/z", "usez")
    need(out, r"^usez=0$", "a program with the library")
    need(out, r"^zlib 1\.4$", "the library's version")

    # Who builds, and what they reach.
    out = b.status(f"cd /root && wget -q https://10.0.2.2:{server.port}/who.tar && tar -xf who.tar && pkg build ./who && "
                   f"pkg install {built}/who-1.0-2.cpk && {{ u=$(id -u pkgbuild); grep -lsE \"^Uid:[[:space:]]+$u[[:space:]]\" "
                   "/proc/[0-9]*/status; cd /usr/share/who; } && "
                   "for f in *; do echo \"$f: $(cat $f)\"; done; ls -ln /usr/share/who /usr/share/doc/who", "who")
    need(out, r"^who=0$", "a port that says who built it")
    need(out, r"^user: pkgbuild$", "the user who builds")
    need(out, r"^privileges: none$", "that user's privileges: none")
    need(out, r"^key: .*Permission denied$", "the key, which that user cannot read")
    need(out, r"^keys: .*Permission denied$", "the trusted keys, which that user cannot add to")
    need(out, r"^where: /var/lib/pkg/build/work/stage/usr/share/who$", "where it was built")
    if re.search(r"^/proc/\d+/status$", out, re.M):
        raise Fail(f"a process of the build is left: {out!r}")
    if len(re.findall(r"^-rw-------\s+1 0\s+0\s.* (?:user|privileges|key|keys|where|names)$", out, re.M)) != 6:
        raise Fail(f"six files of root's, for root alone: {out!r}")
    need(out, r"^-rw-r--r--\s+1 0\s+0\s.* README$", "the port's own file")
    for name, why in (("fails", "its build failed"), ("short", "not everything that the recipe names was built"),
                      ("untested", "its test failed")):
        out = b.status(f"cd /root && pkg build ./{name}", "bad")
        need(out, r"^bad=1$", f"pkg build {name}")
        need(out, rf"^pkg build: {name}: {why}$", f"pkg build {name}")
        if "went on" in out:
            raise Fail("a build went on after a command that failed")
    out = b.status("cd /root && pkg build --no-test ./untested; ls -A /var/lib/pkg/build /run/pkg-build.lock", "notest")
    need(out, r"^pkg build: untested 1: \S+$", "pkg build --no-test")
    need(out, r"^notest=1$", "nothing left of the builds")

    # Programs without a build script are tested too, a prefix may be the root, and versions compare as pkg's do.
    out = b.status(f"cd /root && pkg build ./rooted && pkg install {built}/rooted-1.cpk && ls /etc/rooted.conf && "
                   "{ /usr/bin/rooted; echo \"it says $?\"; } && pkg verify rooted", "rooted")
    need(out, r"^rooted=0$", "a port whose prefix is the root")
    need(out, r"^rooted under / ran$", "the test of a port without a build script")
    need(out, r"^it says 7$", "the program at the root's prefix")
    out = b.status("cd /root && pkg build ./unrun", "newer")
    need(out, r"^pkg build: unrun: not installed: fortunes=1\.0\.1 ", "a version that is not there")
    need(out, r"^newer=1$", "a version that is not there")
    out = b.status("cd /root && sed -i 's/1\\.0\\.1/1.0/' unrun/port && pkg build ./unrun", "unrun")
    need(out, r"^pkg build: unrun: its test failed$", "the failed test of a port without a build script")
    need(out, r"^unrun=1$", "the failed test of a port without a build script")

    # The key that this system signs with is one that it trusts, and no other system does.
    out = b.status(f"pkg remove hello && mv /etc/pkg/keys/build.pub /root/ && pkg install {built}/hello-1.1.cpk", "untrusted")
    need(out, r"^untrusted=3$", "a package signed with a key that is not trusted")
    need(b.status("mv /root/build.pub /etc/pkg/keys/ && pkg verify", "back"), r"^back=0$", "the key put back")
    results.append("p. pkg install ports; pkg build made packages of hello, the fortunes, fortune (refused before them) and "
                   "libdemo, and of zlib from its source archive, refused unopened while one byte of it was another; its own "
                   "test passed, and a program was built with it. The user pkgbuild builds, with no privilege, and read "
                   "neither the key nor wrote beside the trusted ones; a process that a build left was ended; a build and a "
                   "test that failed made no package; without this system's key the package was refused")


def stage_ports(args, results, inst):
    work = args.workdir
    tls, www = os.path.join(work, "tls"), os.path.join(work, "www")
    tlstest.make_test_certs(tls, ip="10.0.2.2")
    os.makedirs(www, exist_ok=True)
    shutil.copy(os.path.join(tls, "ca.pem"), os.path.join(www, "testca.pem"))
    publish(www, args.repo, args.sign_key, 1)
    server = tlstest.Server(www, tls, "server")
    untrusted = tlstest.Server(www, tls, "untrusted")
    plain = tlstest.Server(www)
    port = free_port()
    env = {"QEMU_DISKS": "boot", "QEMU_NET_HOSTFWD": f"tcp:127.0.0.1:{port}-:22"}
    b = Boot("ports", inst["target"], work, env, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        # The boot is a long run of commands, so each has a budget of its own
        # (Boot.per_command): `pkg install git` (15 MiB fetched over HTTPS and
        # verified) took 146 s on x86-64 under TCG with this debug kernel
        # (2026-11-19), and AArch64 under TCG is the slower of the two.
        b.per_command(360)
        need(b.text(), r"^init: switched to the disk root \S+ ", "the installed boot")
        out = b.status(f"wget -q -O /tmp/testca.pem http://10.0.2.2:{plain.port}/testca.pem && "
                       "cat /tmp/testca.pem >> /etc/ssl/certs/ca-certificates.crt && "
                       f"echo 'ports https://10.0.2.2:{server.port}/ports' > /etc/pkg/repos.conf", "ca")
        need(out, r"^ca=0$", "the test CA in the bundle and the ports repository in repos.conf")

        # a. Install.
        out = b.status("pkg update && pkg install nano", "inst")
        need(out, r"^inst=0$", "pkg update && pkg install nano")
        need(out, r"^pkg: fetching nano-9\.3\.cpk from ports$", "nano fetched")
        files = need(out, r"^pkg: installing nano-9\.3 \((\d+) files?\)$", "nano installed").group(1)
        if "/ports/nano-9.3.cpk" not in server.paths():
            raise Fail(f"the server saw {server.paths()}; nano-9.3.cpk was not fetched from it")
        results.append(f"a. pkg update && pkg install nano: nano-9.3.cpk fetched over HTTPS, {files} files installed")

        stage_curl(b, results, www, server, untrusted)
        stage_git(b, results, work, www, server)
        stage_sqlite(b, results)
        stage_valkey(b, results)
        stage_openssl(b, results, server)
        stage_python(b, results, www, server, untrusted)
        stage_perl(b, results, www, server)
        stage_make(args, b, results, www, server)
        stage_ceesafec(args, b, results, www, server)
        stage_build(args, b, results, www, server)

        login_key(work, b)
        waited = ssh_wait(work, port, strict=False)
        results.append(f"ssh: key login as root in {waited:.1f} s")
        stage_nano(work, results, port)
        stage_tmux(work, b, results, port)
        stage_openssh(work, b, results, port)
        stage_ceessh(work, b, results, port)

        # z. What the Linux personality lacked. First a call it lacks on
        # purpose (splice, from a program the system's own tcc
        # compiles), so the check is seen to find a line when there is one.
        out = b.status("printf '#include <stdio.h>\\n#include <unistd.h>\\n#include <sys/syscall.h>\\n"
                       "int main(void){printf(\"probe-pid=%%d\\\\n\",(int)getpid());fflush(stdout);"
                       "return syscall(SYS_splice,0,0,1,0,1,0)==-1?0:1;}\\n' > /tmp/unimpl.c && "
                       "tcc -o /tmp/unimpl /tmp/unimpl.c && /tmp/unimpl", "probe")
        need(out, r"^probe=0$", "the probe's splice refused (tcc on the target)")
        probe = need(out, r"^probe-pid=(\d+)$", "the probe's pid").group(1)
        out = b.run("dmesg | grep 'unimplemented system call' ; echo dmesg-done")
        lines = re.findall(r"linux: pid (\d+) \(([^)]*)\): unimplemented system call (\d+)$", out, re.M)
        if not any(pid == probe and name == "unimpl" for pid, name, _ in lines):
            raise Fail(f"the probe (pid {probe}, unimpl) made a call the personality lacks and the kernel's log has "
                       f"no line for it: the check below would see nothing (a release kernel does not log DEBUG; "
                       f"test-ports runs on a debug build)")
        ported = sorted({f"{name}: system call {nr}" for _, name, nr in lines if name in PORT_PROGRAMS})
        if ported:
            raise Fail("system calls the Linux personality lacks, made by the ports:\n" + "\n".join(ported))
        base = sorted({f"{name} {nr}" for pid, name, nr in lines if pid != probe and name not in PORT_PROGRAMS})
        results.append(f"z. the kernel's log names the probe's unimplemented call (pid {probe}) and none made by "
                       f"{', '.join(sorted(PORT_PROGRAMS))}" +
                       (f"; the base system's, not this test's: {', '.join(base)}" if base else ""))
        rc = b.finish()
        if rc != install_test.EXIT_SUCCESS:
            raise Fail(f"ports boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    finally:
        server.shutdown()
        untrusted.shutdown()
        plain.shutdown()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--repo", required=True, help="the ports repository (make server-ports's SERVER_REPO)")
    ap.add_argument("--zlib-source", required=True, help="zlib's archive, for step m")
    ap.add_argument("--ceesafec-seed", required=True, help="the archive of the C that ceesafec makes of itself")
    ap.add_argument("--sign-key", required=True, help="the key the build signed it with (PKGSIGN_KEY)")
    ap.add_argument("--arch", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=240.0, help="per boot")
    args = ap.parse_args()
    os.environ["TERM"] = "xterm-256color"   # what the ssh client asks the server's pty to be
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    results = []
    try:
        inst = install_test.stage_install(args, results)
        stage_ports(args, results, inst)
    except (Fail, tlstest.CertError) as e:
        for r in results:
            print(f"test-ports: {r}")
        print(f"test-ports: FAIL: {e} (logs in {args.workdir})")
        return 1
    for r in results:
        print(f"test-ports: {r}")
    print("test-ports: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
