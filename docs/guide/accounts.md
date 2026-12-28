# Accounts, scheduled jobs, logs and the clock

What a machine that other people or programs use needs beside root. Boot
the installed system:

<!-- test: session x86_64 prompt="cosmo$ " login -->
```sh
qemu-system-x86_64 -machine q35 -cpu qemu64,+nx -smp 2 -m 512M \
    -drive if=pflash,format=raw,readonly=on,file=efi-x86_64.fd \
    -drive if=none,id=boot,format=raw,file=disk.img -device ide-hd,bus=ide.0,drive=boot,bootindex=1 \
    -device virtio-rng-pci \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=net0 \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    -nographic -no-reboot
```

On AArch64:

<!-- test: session aarch64 prompt="cosmo$ " login -->
```sh
qemu-system-aarch64 -machine virt -cpu cortex-a72 -smp 2 -m 512M \
    -drive if=pflash,format=raw,readonly=on,file=efi-aarch64.fd \
    -drive if=none,id=boot,format=raw,file=disk.img -device virtio-blk-pci,drive=boot,bootindex=1 \
    -device virtio-rng-pci \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=net0 \
    -semihosting-config enable=on,target=native \
    -nographic -no-reboot
```

## Accounts

`adduser` makes an account with a home under `/home`, and `addgroup` a
group. With `-D` it asks for no password, so nobody can log in as `mia`
until `passwd mia` sets one, or a key is put in
`/home/mia/.ssh/authorized_keys` for ssh:

<!-- test: console -->
```console
cosmo$ adduser -D mia
cosmo$ addgroup staff && adduser mia staff
cosmo$ id mia
uid=1000(mia) gid=1000(mia) groups=1000(mia),1001(staff)
cosmo$ su mia -c 'id -u; cat /etc/shadow'
1000
cat: can't open '/etc/shadow': Permission denied
```

An account that is not root has no [privileges](privileges.md) at all.
There is no `sudo`: what needs root is done as root. `deluser
--remove-home mia` takes the account and its files away.

## Scheduled jobs

The `crond` service runs them. The image has its definition but does not
start it; copying the definition to `/etc/svc` makes it a service, now and
at every boot:

<!-- test: console -->
```console
cosmo$ cp /usr/share/svc/crond /etc/svc/
cosmo$ svc start crond
cosmo$ echo '30 4 * * * date >> /home/mia/log' | crontab -u mia -
cosmo$ crontab -u mia -l
30 4 * * * date >> /home/mia/log
```

That job runs as mia at 04:30 each day (UTC: there is no time zone).
`crontab -e` opens root's own table in `vi`; `-u` names another account's,
and only root can use it. What a job prints goes to `/var/log/svc/crond`.

## The system log

What programs log (`logger`, `syslog(3)`) and what the kernel says is kept
in `/var/log/messages`, across reboots. At a megabyte it becomes
`messages.1`, up to `messages.4`:

<!-- test: console -->
```console
cosmo$ logger -t backup finished
cosmo$ sleep 1; grep backup: /var/log/messages
...user.notice backup: finished
```

Each service's own output is in `/var/log/svc`, by the service's name.

What privileges were used for, and refused, is in `/var/log/audit`: disks
mounted, the clock and the network set, a login becoming its user, and who
tried without the right to. Only root can read it:

<!-- test: console -->
```console
cosmo$ mount -t ramfs none /mnt && umount /mnt
cosmo$ sleep 3; grep -c 'mount /mnt' /var/log/audit
2
```

## The clock

The clock is set at boot from the machine's own and then drifts, and a
clock that is far off breaks https and package updates. The `ntpd` service
keeps it in step with the servers in `/etc/ntp.conf`, which names
pool.ntp.org; put your network's own server there if it has one. Like
`crond` it is yours to start:

<!-- test: console -->
```console
cosmo$ cp /usr/share/svc/ntpd /etc/svc/
cosmo$ svc start ntpd
```

`adjtimex` shows what the clock is being corrected by. Then power off:

<!-- test: console -->
```console
cosmo$ poweroff
...init: power off requested
```

Next: [Known limitations](limitations.md).
