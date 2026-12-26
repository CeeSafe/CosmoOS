#!/usr/bin/env python3
"""Roadmap 1.3 R2's acceptance test: first boot without a console
(docs/userland/design.md, "First boot without a console";
docs/userland/testing.md, "test-cloud").

    cloud_test.py --cloud cosmoos-ARCH-cloud.qcow2 --workdir DIR

The cloud image (scripts/mkcloudimage.py) is converted to a raw disk four
times its size and booted alone, with a NoCloud seed this harness writes
(tools/mkseed.py) attached as a second virtio disk:

  seed    ISO 9660 with Joliet. meta-data names an instance id and a
          local-hostname; user-data (#cloud-config) a hostname, which wins,
          and a key made for the run; network-config gives eth0, matched by
          its MAC, 10.0.2.50/24 via 10.0.2.2 and name server 10.0.2.3.
          QEMU forwards a host port to 10.0.2.50:22, the seed's address,
          not the DHCP one (10.0.2.15). The kernel says the disk grew,
          cosmo-grow moves the table, the pool grows; cosmo-seed names the
          seed, the host name, one key added, eth0's address and the
          instance applied. The host's OpenSSH logs in with the seed's key:
          `hostname` is the seed's, `df -k /` is the root partition's whole
          4 KiB blocks, and the partition ends at the disk's last usable
          sector (read on the host after power-off).
  again   The same disk, the same seed written as FAT12: nothing grows,
          `instance ... already applied`, the address is set again (the
          kernel keeps none), and ssh logs in; the key is in
          authorized_keys once and the host name is kept.
  noseed  Another copy of the image, four times its size, no seed:
          cosmo-seed says nothing, eth0 is DHCP's 10.0.2.15, the root grew,
          and the console reaches a shell as an installed system's does.
  amazon  The unseeded disk again, on a machine whose firmware says "Amazon
          EC2" and whose network has a settings service at 169.254.169.254
          (tests/boot/cloud_service.py), which wants a token: cosmo-seed takes
          the host name and the key from it, and ssh logs in with that key.
  google  The same disk on "Google Compute Engine", another instance: the host
          name is the user-data's, the key is there already, and one that ends
          some day is left out. The disk is a SCSI one now, as Google's are, so
          the root is on `sda`; while the machine runs another is attached
          (QMP), is `sdb` with its size, serial and two partitions, takes 6 MiB
          that read back the same, and is detached, after which `sdb` is gone.
  silent  Amazon's machine with nobody at that address: the boot says so and
          goes on, and ssh logs in all the same.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import os
import re
import secrets
import shlex
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import install_test  # noqa: E402
import net_login_test  # noqa: E402
from install_test import Boot, Fail, need, no_free_warning, parse_gpt, SS, EXIT_SUCCESS  # noqa: E402
from net_login_test import MAC, free_port, ssh_run, ssh_wait  # noqa: E402
from pci_hotplug_test import Qmp, wait_line, write_gpt  # noqa: E402

ADDR = "10.0.2.50"
GPT_TAIL = 16384 // SS + 1   # the backup entries and header after the last usable sector


def make_disk(cloud, path):
    """The cloud image as a raw disk four times its size: (old sectors, new sectors)."""
    subprocess.run(["qemu-img", "convert", "-q", "-f", "qcow2", "-O", "raw", cloud, path], check=True)
    old_n = os.path.getsize(path) // SS
    with open(path, "r+b") as f:
        f.truncate(4 * old_n * SS)
    return old_n, 4 * old_n


def make_seed(work, fmt, iid, host, pub):
    d = os.path.join(work, "seed-files")
    os.makedirs(d, exist_ok=True)
    files = {
        "meta-data": f"instance-id: {iid}\nlocal-hostname: not-this-one\n",
        "user-data": f"#cloud-config\nhostname: {host}\nssh_authorized_keys:\n  - {pub}\n",
        "network-config": ("version: 2\n"
                           "ethernets:\n"
                           "  primary:\n"
                           "    match:\n"
                           f"      macaddress: \"{MAC}\"\n"
                           f"    addresses: [{ADDR}/24]\n"
                           "    gateway4: 10.0.2.2\n"
                           "    nameservers:\n"
                           "      addresses: [10.0.2.3]\n"),
    }
    paths = []
    for name, text in files.items():
        p = os.path.join(d, name)
        with open(p, "w") as f:
            f.write(text)
        paths.append(p)
    out = os.path.join(work, f"seed-{fmt}.img")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mkseed.py"), "--format", fmt, out] + paths,
                   check=True)
    return out


def seed_env(seed, port):
    env = {"QEMU_DISKS": "boot", "QEMU_NET_HOSTFWD": f"tcp:127.0.0.1:{port}-{ADDR}:22"}
    if seed:
        env["QEMU_EXTRA"] = (os.environ.get("QEMU_EXTRA", "") +
                             f" -drive if=none,id=seed,format=raw,file={seed} -device virtio-blk-pci,drive=seed").strip()
    return env


def grown_root(disk_path, n):
    """After power-off: the root partition's last sector is the disk's last usable one. Its size in 4 KiB blocks."""
    _, parts = parse_gpt(open(disk_path, "rb").read())
    if len(parts) != 2 or parts[1][4] != n - GPT_TAIL - 1:
        raise Fail(f"{os.path.basename(disk_path)}: partitions {parts}, expected the root to end at {n - GPT_TAIL - 1}")
    return (parts[1][4] - parts[1][3] + 1) * SS // 4096


def check_grew(log, old_n, n, what):
    need(log, rf"^\[ INFO\] part: \S+: the disk grew after its partition table was written \(backup header "
              rf"at sector {old_n - 1} of {n}\)$", f"{what}: the kernel's line for a disk that grew")
    need(log, rf"^cosmo-grow: \S+: the partition table now covers {n} sectors \(it covered {old_n}\)$",
         f"{what}: cosmo-grow moving the table")
    return int(need(log, r"^\[ INFO\] cosmofs: member 0 grows from \d+ to (\d+) blocks$",
                    f"{what}: the root's pool growing").group(1))


def ssh_facts(work, port):
    rc, out = ssh_run(work, port, True, "hostname; df -k / | tail -n 1; grep -c . /root/.ssh/authorized_keys; "
                                        "ip -4 addr show eth0; echo facts-ok")
    if rc != 0 or "facts-ok" not in out:
        raise Fail(f"ssh: the facts: status {rc}, output {out!r}")
    return out


def stage_seed(args, results, cloud, key_pub, iid, host):
    work = args.workdir
    disk = os.path.join(work, "cloud.img")
    old_n, n = make_disk(cloud, disk)
    seed = make_seed(work, "iso", iid, host, key_pub)
    port = free_port()
    b = Boot("seed", disk, work, seed_env(seed, port), args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, r"^init: switched to the disk root \S+ \(root=boot-disk\)$", "the cloud image's boot")
        blocks = check_grew(log, old_n, n, "the seeded boot")
        no_free_warning(log, "the grown root's mount")
        need(log, r"^cosmo-seed: seed on \S+ \(ISO 9660\)$", "cosmo-seed finding the seed")
        need(log, rf"^cosmo-seed: host name {host}$", "cosmo-seed setting the host name")
        need(log, r"^cosmo-seed: 1 SSH key\(s\) added to /root/\.ssh/authorized_keys$", "cosmo-seed adding the key")
        need(log, rf"^cosmo-seed: eth0 {re.escape(ADDR)}/24 via 10\.0\.2\.2", "cosmo-seed setting eth0's address")
        need(log, rf"^cosmo-seed: instance {iid} applied$", "cosmo-seed recording the instance")
        need(log, r"^svc: dropbear started$", "the ssh server")
        waited = ssh_wait(work, port, strict=False)
        out = ssh_facts(work, port)
        need(out, rf"^{host}$", "hostname over ssh")
        df_kib = int(need(out, r"^\S+\s+(\d+)\s+\d+\s+\d+\s+\d+%\s+/$", "df -k / over ssh").group(1))
        need(out, r"^1$", "the key once in authorized_keys")
        need(out, rf"^\s+inet {re.escape(ADDR)}/24 ", "eth0's static address (ip addr)")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"seeded boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    root_blocks = grown_root(disk, n)
    if blocks != root_blocks or df_kib != 4 * root_blocks:
        raise Fail(f"the pool grew to {blocks} blocks and df says {df_kib} KiB; the root partition holds "
                   f"{root_blocks} blocks ({4 * root_blocks} KiB)")
    results.append(f"seed: PASS in {b.elapsed():.1f}s ({old_n} -> {n} sectors, the pool to {blocks} blocks, df "
                   f"{df_kib} KiB = the root partition; ISO seed: host name {host}, eth0 {ADDR}/24; ssh with the "
                   f"seed's key {waited:.1f}s after the prompt)")
    return disk, port, df_kib


def stage_again(args, results, disk, port, key_pub, iid, host, df_kib):
    """`port` is the first boot's: known_hosts names the host key by it."""
    work = args.workdir
    seed = make_seed(work, "fat", iid, host, key_pub)
    b = Boot("again", disk, work, seed_env(seed, port), args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        if re.search(r"the disk grew after|^cosmo-grow:|cosmofs: member 0 grows", log, re.M):
            raise Fail("the second boot grew the disk again")
        need(log, r"^cosmo-seed: seed on \S+ \(FAT\)$", "cosmo-seed finding the FAT seed")
        need(log, rf"^cosmo-seed: instance {iid} already applied$", "the instance already applied")
        if re.search(r"^cosmo-seed: (host name |\d+ SSH key)", log, re.M):
            raise Fail("the second boot of the same instance applied the host name or keys again")
        need(log, rf"^cosmo-seed: eth0 {re.escape(ADDR)}/24 via 10\.0\.2\.2", "eth0's address set again")
        ssh_wait(work, port, strict=True)   # the host key was kept
        out = ssh_facts(work, port)
        need(out, rf"^{host}$", "the host name kept")
        need(out, rf"^\S+\s+{df_kib}\s", "df -k / unchanged")
        need(out, r"^1$", "the key still once in authorized_keys")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"second boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"again: PASS in {b.elapsed():.1f}s (FAT seed, instance already applied, nothing grown; eth0 "
                   f"{ADDR}/24 again; the same host key, host name and one key)")


def stage_noseed(args, results, cloud):
    work = args.workdir
    disk = os.path.join(work, "noseed.img")
    old_n, n = make_disk(cloud, disk)
    b = Boot("noseed", disk, work, {"QEMU_DISKS": "boot"}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, r"^init: switched to the disk root \S+ \(root=boot-disk\)$", "the unseeded boot")
        blocks = check_grew(log, old_n, n, "the unseeded boot")
        if re.search(r"^cosmo-seed:", log, re.M):
            raise Fail("cosmo-seed said something with no seed attached")
        need(log, r"^\[ INFO\] dhcp: eth0: bound to 10\.0\.2\.15 ", "eth0 on DHCP")
        out = b.run("df -k / | tail -n 1; ls /var/lib/cloud 2>&1; echo look-ok")
        need(out, r"^look-ok$", "the unseeded console")
        need(out, rf"^\S+\s+{blocks * 4}\s", "df / after the root grew")
        need(out, r"No such file or directory", "no /var/lib/cloud without a seed")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"unseeded boot: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    grown_root(disk, n)
    results.append(f"noseed: PASS in {b.elapsed():.1f}s (no line from cosmo-seed, eth0 by DHCP, the pool to "
                   f"{blocks} blocks)")
    return disk


# ---- a cloud's settings service ----

MAKERS = {"amazon": ("Amazon EC2", "m7i.large"), "google": ("Google", "Google Compute Engine")}
SERVICE = "169.254.169.254"
CLOUD_ADDR = "169.254.0.15"


def machine_file(work, cloud):
    """The SMBIOS structure that says whose machine it is (QEMU's options cannot hold a blank here)."""
    maker, product = MAKERS[cloud]
    path = os.path.join(work, f"{cloud}.smbios")
    with open(path, "wb") as f:
        f.write(bytes([1, 27, 0, 1, 1, 2, 0, 3]) + bytes(range(1, 17)) + bytes([6, 0, 0]) +
                b"\0".join(s.encode() for s in (maker, product, "serial-1")) + b"\0\0")
    return path


def cloud_env(work, port, cloud, instance, host, serve=True):
    env = {"QEMU_DISKS": "boot", "QEMU_NIC": "virtio", "QEMU_NET_HOSTFWD": f"tcp:127.0.0.1:{port}-{CLOUD_ADDR}:22",
           "QEMU_NET_OPTS": f",net=169.254.0.0/16,host=169.254.0.2,dns=169.254.0.3,dhcpstart={CLOUD_ADDR}",
           "QEMU_EXTRA": (os.environ.get("QEMU_EXTRA", "") + f" -smbios file={machine_file(work, cloud)}").strip()}
    if serve:
        run = os.path.join(work, f"service-{cloud}.sh")
        with open(run, "w") as f:
            f.write("#!/bin/sh\nexec " + shlex.join([
                sys.executable, os.path.join(ROOT, "tests", "boot", "cloud_service.py"), cloud, instance, host,
                os.path.join(work, "id_ed25519.pub"), os.path.join(work, f"service-{cloud}.log")]) + "\n")
        os.chmod(run, 0o755)
        env["QEMU_NET_OPTS"] += f",guestfwd=tcp:{SERVICE}:80-cmd:{run}"
    return env


def hot_disk(b, work, port):
    """A disk attached to the running machine's SCSI bus, written, read back and detached."""
    path = os.path.join(work, "hot.img")
    write_gpt(path, 16)
    q = Qmp(b.qmp_path, time.monotonic() + 30)
    start = len(b.text())
    q.cmd("blockdev-add", driver="raw", **{"node-name": "hot"}, file={"driver": "file", "filename": path})
    q.cmd("device_add", driver="scsi-hd", id="hotdisk", bus="scsi0.0", lun=7, drive="hot", serial="added-later")
    wait_line(b, r"virtio-scsi: \S+: target 0 unit 7 is sdb, a disk of 16 MiB, serial added-later", start, 30,
              "google: a disk attached while the machine runs")
    wait_line(b, r"^\[ INFO\] part: sdb registered after boot: 2 partition\(s\)", start, 30, "google: its partitions")
    # On the console: a login over ssh has no privilege to open a disk (docs/guide/privileges.md).
    out = b.status("dd if=/dev/urandom of=/tmp/hot bs=64k count=96 && dd if=/tmp/hot of=/dev/sdb2 bs=64k && sync && "
                   "dd if=/dev/sdb2 bs=64k count=96 | cmp - /tmp/hot && rm /tmp/hot", "hot")
    need(out, r"^hot=0$", "google: the attached disk's data")
    with open(path, "rb") as f:
        f.seek(5 << 20)   # sdb2 begins there
        if not any(f.read(6 << 20)):
            raise Fail("google: nothing was written to the attached disk")
    start = len(b.text())
    q.cmd("device_del", id="hotdisk")
    wait_line(b, r"virtio-scsi: \S+: sdb \(target 0 unit 7\) is gone", start, 30, "google: the disk detached")
    rc, out = ssh_run(work, port, True, "test ! -e /dev/sdb && test -e /dev/sda && echo gone-ok")
    if rc != 0 or "gone-ok" not in out:
        raise Fail(f"google: /dev after the disk was detached: status {rc}, output {out!r}")


def stage_cloud(args, results, disk, port, cloud, instance, host):
    """`disk` is the unseeded one: its instance was never recorded, or is another cloud's."""
    work = args.workdir
    name = MAKERS[cloud][0 if cloud == "amazon" else 1]
    env = cloud_env(work, port, cloud, instance, host)
    if cloud == "google":
        env["QEMU_DISK_BUS"] = "scsi"
    b = Boot(cloud, disk, work, env, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, rf"smbios: \d\.\d, {re.escape(' '.join(MAKERS[cloud]))}, ", f"{cloud}: the machine's name")
        need(log, rf"^cosmo-seed: {name}$", f"{cloud}: cosmo-seed knowing the cloud")
        full = host + (".ec2.internal" if cloud == "amazon" else "")
        need(log, rf"^cosmo-seed: host name {re.escape(full)}$", f"{cloud}: the host name")
        added = 1 if cloud == "amazon" else 0
        need(log, rf"^cosmo-seed: {added} SSH key\(s\) added to /root/\.ssh/authorized_keys", f"{cloud}: the key")
        if cloud == "google":
            need(log, r"^cosmo-seed: 1 SSH key\(s\) that end some day are left out$", "google: the key that ends")
        need(log, rf"^cosmo-seed: instance {instance} applied$", f"{cloud}: the instance recorded")
        need(log, r"^svc: dropbear started$", f"{cloud}: the ssh server")
        ssh_wait(work, port, strict=cloud != "amazon")
        out = ssh_facts(work, port)
        need(out, rf"^{re.escape(full)}$", f"{cloud}: hostname over ssh")
        need(out, r"^1$", f"{cloud}: the key once in authorized_keys")
        if cloud == "google":
            need(log, r"virtio-scsi: \S+: target 0 unit 0 is sda, a disk of \d+ MiB, serial boot-disk",
                 "google: the SCSI disk")
            need(log, r"^init: switched to the disk root sda\S* \(root=boot-disk\)$", "google: the root on it")
            hot_disk(b, work, port)
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"{cloud}: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    asked = open(os.path.join(work, f"service-{cloud}.log")).read().splitlines()
    if any(a.split()[2] not in ("200", "404") for a in asked):
        raise Fail(f"{cloud}: its service refused a request: {asked}")
    results.append(f"{cloud}: PASS in {b.elapsed():.1f}s ({len(asked)} requests; host name {full}; ssh with the key that "
                   "the service gave" + ("; the root on a SCSI disk, another attached and detached" if cloud == "google"
                                         else "") + ")")


def stage_silent(args, results, disk, port, host):
    """Amazon's machine, and nobody at the service's address."""
    work = args.workdir
    b = Boot("silent", disk, work, cloud_env(work, port, "amazon", "", "", serve=False), args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        need(log, r"^cosmo-seed: Amazon EC2: no answer from its settings service: ", "a service that does not answer")
        ssh_wait(work, port, strict=True)
        need(ssh_facts(work, port), rf"^{host}$", "the host name kept")
        rc = b.finish()
        if rc != EXIT_SUCCESS:
            raise Fail(f"silent: QEMU exit code {rc}")
    except Exception:
        b.kill()
        raise
    results.append(f"silent: PASS in {b.elapsed():.1f}s (no service: said, and the boot went on)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cloud", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--timeout", type=float, default=240.0, help="per boot")
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    key = os.path.join(args.workdir, "id_ed25519")
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "cloud-test", "-f", key], check=True)
    key_pub = open(key + ".pub").read().strip()
    tag = secrets.token_hex(4)
    iid, host = f"iid-cloud-test-{tag}", f"cloudy-{tag}"
    results = []
    t0 = time.monotonic()
    try:
        disk, port, df_kib = stage_seed(args, results, args.cloud, key_pub, iid, host)
        stage_again(args, results, disk, port, key_pub, iid, host, df_kib)
        disk = stage_noseed(args, results, args.cloud)
        port = free_port()
        stage_cloud(args, results, disk, port, "amazon", f"i-{tag}", f"amazon-{tag}")
        stage_cloud(args, results, disk, port, "google", f"45200317{int(tag, 16)}", f"google-{tag}")
        stage_silent(args, results, disk, port, f"google-{tag}")
    except Fail as e:
        for r in results:
            print(f"test-cloud: {r}")
        print(f"test-cloud: FAIL: {e} (logs in {args.workdir})")
        return 1
    for r in results:
        print(f"test-cloud: {r}")
    print(f"test-cloud: PASS in {time.monotonic() - t0:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
