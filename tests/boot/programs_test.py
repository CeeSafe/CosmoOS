#!/usr/bin/env python3
"""A machine that runs only signed programs (backlog BOOT-4; docs/kernel/security/design.md, "Signed programs").

    programs_test.py --image cosmoos.img --key KEY --workdir DIR [--timeout S]

One disk and one variable store for every boot, as one machine has.

  install   the image installs itself; the setting is off;
  before    a package, a program of somebody's own, a changed one and a script all run. Then the setting is asked for;
  signed    from this start the system's programs run, and the package's, and one that is installed now; the others do
            not, nor does a library that was changed, and a file that was changed is not let in because it was good
            before. What runs cannot be changed. An older system, which would run anything, is refused by the upgrader,
            and a newer one is brought in, whose programs run at once. The services run, but the one of somebody's own;
  asked     \\cosmo.run is gone from the ESP: the firmware has kept the setting. The newer system's programs run, and
            the one before's no longer do. Now `any` is asked for;
  scripts   before that start somebody changed the scripts that start the system: none of them runs, and the console
            still asks who is there;
  alone     nobody answers the loader's question: the setting stays;
  agreed    somebody presses Y: everything runs again;
  older     asked for once more, with a system on the disk from before there was the setting: the loader refuses it.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import io
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import mkbootarchive  # noqa: E402
import mkmanifest  # noqa: E402
import modsign  # noqa: E402
import pkgbuild  # noqa: E402
from encrypt_test import dev_by_size, sparse_disk  # noqa: E402
from install_test import Boot, Fail, firmware_vars, need, EXIT_SUCCESS, ROOT  # noqa: E402

DISK_MIB, SET_MIB = 512, 160
ARCHIVE, WISH = "::/cosmo/boot.tar", "::/cosmo.run"
QUESTION = b"Press Y within ten seconds to agree: "


def other_release(archive, key=None):
    """The boot archive as a release before the setting had it, with no list; or with `key` as a newer one has it,
    whose cosmo-programs is another file and is in its list."""
    out, files = b"", []

    def add(name, data, link=None):
        return mkbootarchive.header(name, len(data), link) + data + bytes(-len(data) % 512)

    with tarfile.open(fileobj=io.BytesIO(archive)) as t:
        for m in t:
            if m.name == "programs":
                continue
            data = b"" if m.issym() else t.extractfile(m).read()
            if key and m.name == "sbin/cosmo-programs":
                data += b"newer"
            if not m.issym():
                files.append((m.name, data))
            out += add(m.name, data, m.linkname if m.issym() else None)
    if key:
        out += add("programs", mkbootarchive.signed_list(files, key))
    return out + bytes(1024)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--key", required=True, help="the key the manifest is signed with")
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=300.0)
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    seed = modsign.read_hex_key(args.key, "signing key")
    arch = os.environ.get("QEMU_ARCH", "x86_64")
    disk, live, variables, parts = (os.path.join(args.workdir, n) for n in ("disk.img", "live.img", "vars.fd", "set.img"))
    sparse_disk(disk, DISK_MIB)
    shutil.copyfile(args.image, live)
    firmware_vars(variables)

    def environment(disks):
        extra = " ".join([os.environ.get("QEMU_EXTRA", "")] + [
            f"-drive if=none,id=x{i},format=raw,file={d} -device virtio-blk-pci,drive=x{i}" for i, d in enumerate(disks[1:])])
        return {"QEMU_DISKS": "boot", "QEMU_VARS": variables, "QEMU_EXTRA": extra.strip()}

    def boots(name, disks, script, answer=None):
        b = Boot(name, disks[0], args.workdir, environment(disks), args.timeout)
        try:
            if answer is not None:
                b.wait_text(QUESTION, 0, "the loader's question")
                if answer:
                    b.proc.stdin.write(answer)
                    b.proc.stdin.flush()
            b.wait_prompt("the first prompt")
            script(b)
            rc = b.finish()
            if rc != EXIT_SUCCESS:
                raise Fail(f"QEMU exit code {rc}, expected {EXIT_SUCCESS}")
        except Fail as e:
            b.kill()
            raise Fail(f"{name}: {e}")
        except BaseException:
            b.kill()
            raise
        print(f"test-programs: {name}: ok in {b.elapsed():.1f}s", flush=True)

    def refused(name, image):
        """The loader gives up on the image, and no kernel starts."""
        path = os.path.join(args.workdir, f"boot-{name}.log")
        with open(path, "wb") as log, open(os.path.join(args.workdir, f"boot-{name}-qemu.log"), "wb") as err:
            p = subprocess.Popen([os.path.join(ROOT, "scripts", "qemu-run.sh"), image], stdin=subprocess.DEVNULL, stdout=log,
                                 stderr=err, env={**os.environ, **environment([image])})
            try:
                end = time.monotonic() + args.timeout
                text = ""
                while "refusing to boot" not in text:
                    if time.monotonic() > end or p.poll() is not None:
                        raise Fail(f"{name}: the loader did not refuse it")
                    time.sleep(0.3)
                    with open(path, encoding="utf-8", errors="replace") as f:
                        text = f.read()
            finally:
                p.kill()
                p.wait()
        need(text, r"^programs: this machine runs only signed programs, and this system is from before there was such a setting\r?$",
             name)
        if "jumping to kernel" in text:
            raise Fail(f"{name}: the kernel started")
        print(f"test-programs: {name}: refused", flush=True)

    def runs(b, what, cmd, says):
        out = b.status(cmd, "ran")
        need(out, r"^ran=0\r?$", f"{what} runs")
        need(out, says, f"{what} runs")

    def does_not(b, what, cmd, why, status=126):
        out = b.status(cmd, "ran")
        need(out, rf"^ran={status}\r?$", f"{what} is refused")
        need(out, why, f"{what} is refused")

    def setting(b, value):
        need(b.run("sysctl kernel.programs"), rf"^kernel\.programs = {value}\r?$", "the setting")

    not_listed = r"programs: {} does not run: it is in no signed list"

    def install(b):
        setting(b, "any")
        dev = dev_by_size(b.run("cosmo-install --list"), DISK_MIB, "the disk")
        need(b.status(f"cosmo-install {dev}", "install"), r"^install=0\r?$", "cosmo-install")

    def own(b):
        """Programs that nobody signed, all of which run without the setting."""
        runs(b, "somebody's own program", "/root/own", r"^any\r?$")
        runs(b, "a script", "/root/script", r"^of my own\r?$")
        runs(b, "a changed program, by the dynamic loader", "/lib/libc.so /root/lib/busybox-dyn echo dynamic", r"^dynamic\r?$")

    def before(b):
        need(b.status("ls /var/lib/programs", "ls"), r"^cosmoos\r?$", "the system's list on the disk")
        need(b.status("pkg update && pkg install fortune busybox-dyn", "pkg"), r"^pkg=0\r?$", "the packages")
        runs(b, "a package's program", "fortune", r"\S")
        b.run("cp /sbin/cosmo-programs /root/own && echo more >> /root/own && mkdir /root/lib && cp /usr/bin/busybox-dyn /root/lib/ && "
              "echo more >> /root/lib/busybox-dyn && cp /sbin/cosmo-programs /root/before")
        b.run("printf '#!/bin/sh\\necho of my own\\n' > /root/script && chmod 755 /root/script")
        b.run("mkdir /root/turned /root/copy && cp /bin/true /root/turned/ && /root/turned/true")
        runs(b, "a program that was changed", "echo more >> /root/turned/true && /root/turned/true && echo turned", r"^turned\r?$")
        own(b)
        b.run("printf 'exec /bin/sh /root/script\\nrestart never\\n' > /etc/svc/mine")
        need(b.status("svc start mine", "svc"), r"^svc=0\r?$", "a service of one's own")
        need(b.run("cosmo-programs"), r"^any\r?$", "what may run")
        need(b.status("cosmo-programs signed", "on"), r"^on=0\r?$", "asking for the setting")
        setting(b, "any")
        need(b.run("cosmo-programs"), r"^from the next start: signed\r?$", "what may run next")

    def strict(b):
        setting(b, r"signed: \d+ files known, \d+ refused")
        does_not(b, "somebody's own program", "/root/own", not_listed.format("/root/own"))
        does_not(b, "a script", "/root/script", not_listed.format("/root/script"))
        runs(b, "a package's program", "fortune", r"\S")

    def services(b, run):
        """The ssh server's service, which is a copy of a signed one, and somebody's own."""
        out = b.run("svc status")
        need(out, rf"^dropbear +{'running' if run else 'stopped'}", "the ssh server")
        return out

    def signed(b):
        need(b.text(), r"^programs: from now on this machine runs only signed ones\r?$", "the firmware keeps it")
        need(b.text(), r"programs: only signed ones run: \d+ files of the system are known", "the kernel's word")
        strict(b)
        services(b, True)
        refusal = r"^svc: /etc/svc/mine: it is in no signed list\r?$"
        need(b.text(), refusal, "somebody's own service, at the start")
        out = b.status("svc start mine", "svc")
        need(out, refusal, "somebody's own service")
        need(out, r"^svc=[1-9]\d*\r?$", "somebody's own service")
        does_not(b, "a program that was changed", "/root/turned/true", not_listed.format("/root/turned/true"))
        runs(b, "a dynamic program", "busybox-dyn echo dynamic", r"^dynamic\r?$")
        does_not(b, "what the dynamic loader maps", "/lib/libc.so /root/lib/busybox-dyn echo dynamic",
                 not_listed.format("a library"), 1)
        runs(b, "a copy of the system's program", "cp /bin/true /root/copy/ && /root/copy/true && echo copied", r"^copied\r?$")
        does_not(b, "that copy, once changed", "echo more >> /root/copy/true; /root/copy/true",
                 not_listed.format("/root/copy/true"))
        runs(b, "a program's file, busy while it runs",
             "cp /bin/busybox /root/busybox; /root/busybox sleep 60 & sleep 1; echo more >> /root/busybox || echo is busy; kill %1",
             r"^is busy\r?$")
        need(b.status("pkg install hello", "pkg"), r"^pkg=0\r?$", "a package, now")
        runs(b, "its program", "hello", r"\S")
        need(b.run("ls /var/lib/programs"), r"^busybox-dyn +cosmoos +fortune +fortunes +hello\r?$", "the lists")
        need(b.status("pkg remove hello", "pkg"), r"^pkg=0\r?$", "removing it")
        need(b.run("ls /var/lib/programs"), r"^busybox-dyn +cosmoos +fortune +fortunes\r?$", "the lists after that")
        dev = dev_by_size(b.run("cosmo-install --list"), SET_MIB, "the older set")
        need(b.status(f"mkdir -p /mnt/set && mount -t vfat -o ro /dev/{dev} /mnt/set", "mount"), r"^mount=0\r?$", "the sets")
        # Packages install, and do not run, with a key that only the disk trusts, and from before packages had lists.
        out = b.status("cp /mnt/set/other.pub /etc/pkg/keys/ && pkg install /mnt/set/other.cpk", "pkg")
        need(out, r"^pkg=0\r?$", "a package by a key of the disk's")
        need(out, r"^other: the kernel refused the list of its files \(.+\): its programs will not run here\r?$", "its list")
        does_not(b, "its program", "other", not_listed.format("/usr/bin/other"))
        out = b.status("pkg install /mnt/set/past.cpk", "pkg")
        need(out, r"^pkg=0\r?$", "a package without a list")
        need(out, r"^past: it brings no signed list of its files: its programs will not run here\r?$", "its list")
        does_not(b, "its program", "past", not_listed.format("/usr/bin/past"))
        need(b.status("pkg remove other past", "pkg"), r"^pkg=0\r?$", "removing them")
        out = b.status("cosmo-upgrade /mnt/set/older", "upgrade")
        need(out, r"^cosmo-upgrade: only signed programs run here \(cosmo-programs\), and /mnt/set/older is from before there was that "
             r"setting: nothing written\r?$", "the older set")
        need(out, r"^upgrade=3\r?$", "the older set")
        need(b.status("cosmo-upgrade /mnt/set/newer", "upgrade"), r"^upgrade=0\r?$", "the newer set")
        need(b.run("tail -c 5 /sbin/cosmo-programs | od -c"), r"n +e +w +e +r\r?$", "the newer program")
        runs(b, "the newer program", "cosmo-programs", r"^signed: \d+ files known, \d+ refused\r?$")
        need(b.run("ls /var/lib/programs"), r"^busybox-dyn +cosmoos +fortune +fortunes\r?$", "the lists after the upgrade")
        # What the test image's start would run, if both of these are there.
        need(b.status("mkdir -p /boot/tests && echo 'echo left behind' > /etc/rc.test", "test"), r"^test=0\r?$", "a test script")

    def asked(b):
        if "left behind" in b.text():
            raise Fail("/etc/rc.test ran")
        need(b.status("rm /etc/rc.test && rmdir /boot/tests", "gone"), r"^gone=0\r?$", "without the test script")
        strict(b)
        does_not(b, "the program that the upgrade replaced", "/root/before", not_listed.format("/root/before"))
        need(b.status("cosmo-programs any", "off"), r"^off=0\r?$", "asking for any")
        need(b.run("cosmo-programs"), r"^from the next start: any, if somebody at the machine agrees\r?$", "what may run next")
        services(b, True)
        need(b.run("echo 'echo left behind' >> /etc/dropbear/start"), r"Text file busy\r?$", "a script that is held")
        need(b.status("mkdir /root/good && for f in /etc/rc /etc/dropbear/start /sbin/cosmo-console; do cp $f /root/good/ && "
                      "cp $f $f.new && sed -i '2i echo left behind' $f.new && mv $f.new $f; done", "changed"),
             r"^changed=0\r?$", "changing the scripts")
        # The server ends and is started again, by the script that was looked at and not by the one that has its name now.
        log = "/var/log/svc/dropbear"
        out = b.status(f"n=$(grep -c started, {log}); kill $(cat /run/svc/dropbear.child); for i in 1 2 3 4 5 6 7 8 9 10; do "
                       f"sleep 1; [ $(grep -c started, {log}) -gt $n ] && break; done; [ $i -lt 10 ]", "again")
        need(out, r"^again=0\r?$", "the ssh server's second start")
        need(b.run(f"sleep 1; grep -c 'left behind' {log}"), r"^0\r?$", "what the second start runs")
        services(b, True)

    def alone(b):
        need(b.text(), r"agree: no answer\r?$", "the question")
        need(b.text(), r"^init: /etc/rc does not run: it is in no signed list\r?$", "the start's script")
        need(b.text(), r"^init: the shell does not run: it is in no signed list\r?$", "the console's script")
        need(b.text(), r"login: root\r?$", "the console's login")
        strict(b)
        b.run("mkdir -p /run/svc; svc start dropbear")
        need(b.run("tail -n 1 /var/log/svc/dropbear"),
             r"^svc: dropbear: not started: /etc/dropbear/start: it is in no signed list\r?$", "the ssh server's script")
        if "left behind" in b.text():
            raise Fail("a script that was changed ran")
        need(b.status("cp /root/good/rc /etc/rc && cp /root/good/start /etc/dropbear/start && "
                      "cp /root/good/cosmo-console /sbin/cosmo-console", "back"), r"^back=0\r?$", "the scripts, as they were")

    def agreed(b):
        need(b.text(), r"^programs: any may run on this machine again\r?$", "the firmware forgets it")
        setting(b, "any")
        own(b)
        need(b.status("cosmo-programs signed", "on"), r"^on=0\r?$", "asking for the setting again")

    try:
        boots("install", [live, disk], install)
        boots("before", [disk], before)
        # An older set and a newer one, as releases have them: under the release's names, with signed sums.
        now = {n: mkmanifest.esp_get(args.image, f"::/cosmo/{n}") for n in ("kernel.elf", "boot.tar", "cmdline")}
        older = other_release(now["boot.tar"])
        sparse_disk(parts, SET_MIB)
        subprocess.run(["mformat", "-i", parts, "-F", "::"], check=True)
        for which, archive in (("older", older), ("newer", other_release(now["boot.tar"], args.key))):
            files = {**now, "boot.tar": archive, "manifest": mkmanifest.sign(seed, [now["kernel.elf"], archive, now["cmdline"]])}
            files = {f"cosmoos-{arch}-{n}": d for n, d in files.items()}
            sums = "".join(f"{hashlib.sha256(d).hexdigest()}  {n}\n" for n, d in files.items()).encode()
            files["SHA256SUMS"] = sums
            files["SHA256SUMS.sig"] = modsign.detached(seed, sums)
            subprocess.run(["mmd", "-i", parts, f"::/{which}"], check=True)
            for n, d in files.items():
                path = os.path.join(args.workdir, "set-" + n)
                with open(path, "wb") as f:
                    f.write(d)
                subprocess.run(["mcopy", "-i", parts, path, f"::/{which}/{n}"], check=True)
        other = os.path.join(args.workdir, "other.key")
        with open(other, "w") as f:
            f.write(os.urandom(32).hex() + "\n")
        script = b"#!/bin/sh\necho it runs\n"
        packages = {n: pkgbuild.pack(n, "1.0", "for the test", [(f"usr/bin/{n}", 0o755, script)], k)
                    for n, k in (("other", other), ("past", args.key))}
        # As the builder made them before there were lists: the archive and its one signature.
        packages["past"] = modsign.signed(packages["past"][:-2 * modsign.TRAILER.size], args.key)
        packages = {f"{n}.cpk": d for n, d in packages.items()}
        packages["other.pub"] = modsign.secret_to_public(modsign.read_hex_key(other, "k")).hex().encode() + b"\n"
        for n, d in packages.items():
            path = os.path.join(args.workdir, n)
            with open(path, "wb") as f:
                f.write(d)
            subprocess.run(["mcopy", "-i", parts, path, f"::/{n}"], check=True)
        boots("signed", [disk, parts], signed)
        if mkmanifest.esp_get(disk, WISH)[:14] != b"COSMORUNsigned":
            raise Fail("\\cosmo.run is not what it should be")
        mkmanifest.esp_put(disk, WISH, bytes(512))
        boots("asked", [disk], asked)
        boots("alone", [disk], alone, answer=b"")
        boots("agreed", [disk], agreed, answer=b"y")
        mkmanifest.esp_put(disk, ARCHIVE, older)
        mkmanifest.resign_image(disk, seed)
        refused("older", disk)
    except Exception as e:
        print(f"test-programs: FAIL: {e}\ntest-programs: logs in {args.workdir}")
        return 1
    print(f"test-programs: PASS ({arch}); logs in {args.workdir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
