#!/usr/bin/env python3
"""mkrelease.py ARCH DEST IMAGE QCOW2 VMDK ISO LOADER KERNEL ARCHIVE MANIFEST CMDLINE UPGRADE VERIFY FETCH PORTS KEY
               PKGKEY BUILD_ID

Collect one architecture's release set (roadmap M6; docs/development.md,
"Releases") into DEST under the names the GitHub release carries. DEST is
created if missing; a DEST that holds anything but an earlier release set
(cosmoos-* and SHA256SUMS*) is refused rather than emptied, so a mistyped
RELEASE_DIR deletes nothing:

    cosmoos-ARCH.img           the signed live image (GPT, ESP)
    cosmoos-ARCH.qcow2         the same image as QCOW2 (QEMU, UTM, KVM
                               clouds) and as a one-file VMDK (VMware,
    cosmoos-ARCH.vmdk          VirtualBox): scripts/mkvmimages.py
    cosmoos-ARCH.iso           the installer ISO, a UEFI CD that installs
                               the image's system (scripts/mkiso.py)
    cosmoos-ARCH-BOOTX64.EFI   the UEFI loader (BOOTAA64.EFI on AArch64)
    cosmoos-ARCH-kernel.elf    \\cosmo\\kernel.elf
    cosmoos-ARCH-boot.tar      \\cosmo\\boot.tar
    cosmoos-ARCH-cmdline       \\cosmo\\cmdline
    cosmoos-ARCH-manifest      \\cosmo\\manifest, signed over the three above
    cosmoos-ARCH-cosmo-upgrade the release's /sbin/cosmo-upgrade, which an
                               installed system runs to move to this release
                               (shell completeness S7)
    cosmoos-ARCH-cosmo-upgrade.cpk
                               a package of cosmo-upgrade, cosmo-verify and
                               cosmo-fetch (FETCH, the HTTPS client
                               cosmo-upgrade --fetch runs, which a release
                               before v1.0.6 lacks), signed with PKGKEY,
                               which a v1.0.3 system's `pkg install -n`
                               checks against the key it shipped with
                               (docs/guide/upgrading.md)
    cosmoos-ARCH-ports.tar     the ports repository (PORTS, `make
                               server-ports`: OpenSSH, curl, git, nano, tmux...;
                               docs/pkg/design.md, "Cross-built ports"),
                               its INDEX and packages as a tar, which
                               scripts/publish-repo.py adds to the
                               published repository
    SHA256SUMS                 `sha256sum -c` format, the files above
    SHA256SUMS.sig             its detached signature with KEY: the
                               COSMOSIG trailer of scripts/modsign.py on its
                               own. The published SHA256SUMS joins both
                               architectures' and is signed again whole by
                               the release workflow.

Every file is a copy of a build output or a pure function of them, the
build id (the package's version) and the keys (Ed25519 is deterministic);
nothing here adds a timestamp, so the set is as reproducible as the build
(scripts/check-reproducible.sh).
"""
import hashlib
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import modsign  # noqa: E402
import pkgbuild  # noqa: E402


def package_version(build_id):
    """v1.0.4 -> 1.0.4; v1.0.4-rc1 -> 1.0.4-0 (before 1.0.4 in pkg's order);
    v1.0.3-12-gabc -> 1.0.3-12; a build with no tag (a bare hash, unknown) 0."""
    m = re.match(r"^v(\d+(?:\.\d+)*)(-rc\d+)?(?:-(\d+)-g[0-9a-f]+)?(?:-dirty)?$", build_id)
    if not m:
        return "0"
    if m.group(2):
        return m.group(1) + "-0"
    return m.group(1) + (f"-{m.group(3)}" if m.group(3) else "")


def ports_tar(repo):
    """The ports repository as a tar: INDEX, then each .cpk by name, every
    member 0644 with no owner and no time (pkgbuild.tar_archive), so two
    builds of one tree make it byte for byte. Only a signed INDEX and the
    packages it names go in."""
    names = sorted(os.listdir(repo))
    with open(os.path.join(repo, "INDEX"), "rb") as f:
        index = f.read()
    listed = sorted(pkgbuild.stanza_field(st, "file") for st in pkgbuild.index_stanzas(index))
    if listed != sorted(n for n in names if n.endswith(".cpk")):
        sys.exit(f"mkrelease: {repo}: INDEX lists {listed}, the directory holds {names}")
    members = [("INDEX", 0o644, index)]
    for n in listed:
        with open(os.path.join(repo, n), "rb") as f:
            members.append((n, 0o644, f.read()))
    return pkgbuild.tar_archive(members)


def main():
    if len(sys.argv) != 19:
        sys.exit(__doc__)
    (arch, dest, image, qcow2, vmdk, iso, loader, kernel, archive, manifest, cmdline, upgrade, verify, fetch, ports,
     key, pkgkey, build_id) = sys.argv[1:]
    os.makedirs(dest, exist_ok=True)
    stray = [f for f in os.listdir(dest) if not (f.startswith("cosmoos-") or f in ("SHA256SUMS", "SHA256SUMS.sig"))]
    if stray:
        sys.exit(f"mkrelease: {dest} holds {', '.join(sorted(stray)[:5])}, which no release set has; "
                 "refusing to write the set over it")
    for f in os.listdir(dest):
        os.remove(os.path.join(dest, f))   # the earlier set: no name of it may outlive this one
    files = [
        (image, f"cosmoos-{arch}.img"),
        (qcow2, f"cosmoos-{arch}.qcow2"),
        (vmdk, f"cosmoos-{arch}.vmdk"),
        (iso, f"cosmoos-{arch}.iso"),
        (loader, f"cosmoos-{arch}-{os.path.basename(loader)}"),
        (kernel, f"cosmoos-{arch}-kernel.elf"),
        (archive, f"cosmoos-{arch}-boot.tar"),
        (cmdline, f"cosmoos-{arch}-cmdline"),
        (manifest, f"cosmoos-{arch}-manifest"),
        (upgrade, f"cosmoos-{arch}-cosmo-upgrade"),
    ]
    tools = []
    for src, name in ((upgrade, "sbin/cosmo-upgrade"), (verify, "sbin/cosmo-verify"), (fetch, "bin/cosmo-fetch")):
        with open(src, "rb") as f:
            tools.append((name, 0o755, f.read()))
    cpk = os.path.join(dest, f"cosmoos-{arch}-cosmo-upgrade.cpk")
    with open(cpk, "wb") as f:
        f.write(pkgbuild.pack("cosmo-upgrade", package_version(build_id),
                              "cosmo-upgrade, cosmo-verify and cosmo-fetch of this release", tools, pkgkey))
    tar = os.path.join(dest, f"cosmoos-{arch}-ports.tar")
    with open(tar, "wb") as f:
        f.write(ports_tar(ports))
    sums = []
    for src, name in files:
        shutil.copyfile(src, os.path.join(dest, name))
    for _, name in files + [(cpk, os.path.basename(cpk)), (tar, os.path.basename(tar))]:
        with open(os.path.join(dest, name), "rb") as f:
            sums.append(f"{hashlib.sha256(f.read()).hexdigest()}  {name}\n")
    text = "".join(sums).encode()
    with open(os.path.join(dest, "SHA256SUMS"), "wb") as f:
        f.write(text)
    with open(os.path.join(dest, "SHA256SUMS.sig"), "wb") as f:
        f.write(modsign.detached(modsign.read_hex_key(key, "secret key"), text))
    sys.stdout.writelines(sums)


if __name__ == "__main__":
    main()
