# Userland: design

## Build and delivery

`userland/userland.mk` builds every program the same way:

```text
$(OUT)/userland/<name>.elf : crt0.o <objects> libc.a   linked with -T userland/user.ld (shared script; since Phase 11 the ELF and
                                                       program headers are inside the text segment and .note.cosmo sits in a PT_NOTE)
USER_CFLAGS = --target=x86_64 $(COMMON_CFLAGS) -fno-pic -fno-pie -ffreestanding? no:
              (no -mgeneral-regs-only: user code uses the FP/SIMD registers, which the kernel saves per thread)
              -nostdinc is NOT used (compiler builtin headers are wanted) but -nostdlib and
              -I libc/include -I kernel/include (for uapi/) -isystem <clang resource dir> are.
```

Programs are listed once (`USER_PROGRAMS := init sh echo cat ls ...`
with a directory per family); the archive entries are generated from
the list: `bin/<name>=$(OUT)/userland/<name>.elf`, `sbin/<name>` for
the system family, `etc/rc=userland/etc/rc`, and `etc/rc.test` only
when `SELFTEST=1`. `init` keeps its `init=` entry (the kernel finds it
by that name) and is also visible at `/boot/init`.

The kernel's boot namespace (`ramfs_populate_boot`) creates `/bin`,
`/sbin`, `/etc` and places archive entries whose first component is
one of those, or `usr`, there: mode 0755 for `bin/`, `sbin/`,
`usr/bin/`, `usr/sbin/` and `usr/libexec/` (the last since the scp-sftp
unit, for `/usr/libexec/sftp-server`), 0644 for `etc/` and the rest of
`usr/`; all other entries go under `/boot` as before. The rule is the
bootstrap namespace policy of the archive (an initramfs-like
convention), documented in `docs/kernel/module/` (the archive) and
`docs/kernel-services/vfs/` (ramfs).

## BusyBox (roadmap M3)

The Linux userland is static musl BusyBox, built from source with the
system (`ports/busybox/README.md`). `/bin/busybox` and one symbolic
link per applet of `ports/busybox/applets` -- the 48 of M3's decision
7, `/bin/sh` among them, M4's `wget`, `nslookup`, `stty` and `tty`, and
the later units' (S1's `ifconfig`, `route`, `netstat`, `arp` and
`hostname`, S2's 33 everyday applets, S3's `ps` and `kill`, S4's `chown`, `chgrp` and `su`, S5's
`reboot`, `halt`, `hwclock` and `ntpd`, S6's `mount` and `umount`) -- come
from the boot archive
(`mkbootarchive.py`'s `NAME@TARGET` entries, ustar type 2; the kernel
makes them with `vfs_symlink` in `ramfs_populate_boot`). A native program
whose name an applet takes is installed as `/bin/cosmo-<name>`
(`native_bin_name` in `userland/userland.mk`): the native shell is
`/bin/cosmo-sh`, and `cosmo-echo`, `cosmo-cat`, `cosmo-ls`, `cosmo-cp`,
`cosmo-mv`, `cosmo-rm`, `cosmo-mkdir`, `cosmo-rmdir`, `cosmo-pwd`,
`cosmo-true`, `cosmo-false` and `cosmo-sleep` likewise; `mkfifo`, `sync`
and the `/sbin` programs keep their names (`/sbin/hostname` beside
BusyBox's `/bin/hostname`, which `PATH` finds first and which also takes
`-s`, `-F` and `-f`; likewise `/sbin/ps` and `/sbin/kill` beside
BusyBox's, which since shell completeness S3 are what `ps` and `kill`
run: `ps` reads `/proc/<pid>/stat` and `status`, and shows sizes and
states the native one does not; and since S6 `/sbin/mount` and
`/sbin/umount` beside BusyBox's, whose `mount -t TYPE SOURCE DIR` is what
`mount` runs, while the native `mount SOURCE DIR TYPE` stays for the
scripts that name `/sbin/mount`). init's self-tests and the
native test scripts name the `cosmo-` programs, because what they test
is the native side.

**The console shell** is the path `/etc/console-shell` names, else
`/bin/cosmo-sh` (`console_shell` in init). `cosmo-install` writes
`/bin/sh` there, so an installed system's console -- and the shell that
runs its `/etc/rc` -- is BusyBox ash, while the boot image keeps the
native shell its interactive harness drives. init starts the console
shell -- not `/etc/rc` -- with `spawnve_session` (`COSMO_SPAWN_SETSID`):
it leads a session whose controlling terminal is the console, its group
in the foreground, so ash's job control (`ASH_JOB_CONTROL`, on since
roadmap M4: `jobs`, `fg`, `bg`, `^Z`) finds the terminal its own; `/etc/rc`
runs without, so what it starts in the background does not hear the
console hang up when rc exits. init gives the shell
`PATH=/bin:/sbin:/usr/bin:/usr/sbin`, `HOME=/root` and `PS1=cosmo$ `, so
either shell shows the prompt the harnesses wait for. `HOME` was `/`
until shell completeness S2; it is root's home now, as `/etc/passwd` and
an ssh session name it, so ash keeps its history in
`/root/.ash_history` (each command as it is entered,
`FEATURE_EDITING_SAVE_ON_EXIT` being off) and `cd` alone goes there. init
makes `/root` (0700) after choosing the root, since the live image's
ramfs root has none. `/etc/rc` runs
`/etc/rc.test` with `cosmo-sh`, and `rc.test` runs its inner shells as
`cosmo-sh -c`: it is the native shell's test. Its commands (`cat`, `ls`,
`cp`, ...) are BusyBox's now.

## init

```text
main(argc, argv):
  --selftest → selftest(); exit(failures ? 1 : 0)        (as before, now on libc)
  --crash    → *(volatile int *)0 = 1
  --block    → pipe(h); read(h[0], &c, 1); exit(5)        (a killable read nothing but the kill ends, for the kernel test)
  --spin     → for (;;) ;                                 (a CPU-bound loop, for the kernel test)
  print "init: CosmoOS userland, pid N"                   (N is 1 only when no self-tests ran first)
  setenv PATH=/bin:/sbin:/usr/bin:/usr/sbin HOME=/root; mkdir /root (after the root is chosen)
  sigaction(SIGUSR2): print "init: power off requested"; sync(); _exit(0)
                                                          (BusyBox poweroff's signal; in the handler,
                                                           so it cannot fall between a check and the wait)
  sigaction(SIGTERM): print "init: restart requested"; sync(); SYS_reboot(COSMO_REBOOT_RESTART)
  sigaction(SIGUSR1): print "init: halt requested"; sync(); SYS_reboot(COSMO_REBOOT_HALT)
                                                          (BusyBox reboot's and halt's, shell completeness
                                                           S5; only PRIV_SYS_ADMIN may send any of the
                                                           three, security S20)
  if stat("/etc/rc") ok: pid = spawnvp("/bin/sh", {"sh", "/etc/rc"}); waitpid(pid); print "init: rc exited N"
  for (;;)
      pid = spawnvp("/bin/sh", {"sh"}, NULL, 0)          (inherits 0,1,2)
      if pid < 0: print error; exit(1)
      loop: w = waitpid(-1, &st, 0)                        (reaps orphans too)
            if w == pid: break
      print "init: shell exited with status N"
      exit(st)                                             (single-shell bring-up policy)
```

### The disk root

Roadmap M2. Before `/etc/rc`, init reads `kernel.root` and
`kernel.rootdev`. Without `root=` nothing happens: the live system. With
it, init mounts `kernel.rootdev` as cosmofs at `/sysroot`, calls
`cosmo_switch_root("/sysroot")` (retrying `-EBUSY` for up to a second, a
process the kernel started may still be leaving), changes to `/`, mounts
a fresh ramfs on `/tmp` with `COSMO_MOUNT_SCRATCH`, which makes its root
01777 (a ramfs's root is otherwise 0755; uid 1000 writing there is
`test-install`'s check), and prints `init: switched to the disk root DEV
(root=SPEC)`. `/etc/rc` and the shell are then the installed system's.
Every failure -- `root=` naming no device, a mount refused, the switch
refused -- prints one line ending `staying on the live root`, undoes what
it did, and the boot continues live. When the shell exits on a disk root,
init calls `sync` and prints `init: disk root synced` before it returns.

Before it checks or mounts the root, init runs `cosmo-tpm boot DEV`, which
opens an encrypted root with the TPM when it has a slot for that ("A key that
the TPM keeps", below) and otherwise runs `cosmo-key unlock --boot
DEV` (roadmap 1.2 B5; `docs/kernel-services/filesystem/cosmofs/design.md`,
"Boot"). For a root that is not encrypted it does one `KEY_INFO` and
exits 0. For an encrypted one it uses slot 0's key file from the ESP the
loader was read from when that slot is one and the file is there;
otherwise it prints `passphrase for cosmo-root: ` on init's console --
every output the console has, serial lines included -- with echo off,
reads a line, tries it on every passphrase slot (Argon2id, in user
space), and hands the master key it opens to the kernel (`KEY_LOAD`),
printing `cosmo-key: cosmo-root unlocked with slot N (argon2id M KiB, T
passes: S s)`. A wrong passphrase is `that passphrase opens no slot`,
and the prompt comes again; after three, `cosmo-key` exits 3 and init
prints `init: three wrong passphrases for the root; restarting` and
restarts the machine, nothing mounted. Any other failure leaves the live
root, with a line saying so. Then the check (`check_root`), then the
mount.

On a disk root, before `/etc/rc` starts any service, init undoes a
package transaction the last boot cut short (`pkg_recover`; roadmap 1.2
B4, PKG-3; `docs/pkg/design.md`, "Transactions"): a `pkg-tx-*` snapshot
left on the root is rolled back to at the next mount, and init reboots
once; the boot after deletes it and the `pkg` lock it was taken under. A
rollback the mount left pending is reported and not retried by another
reboot. Once `/etc/rc` exits 0 and the hold is released, init deletes
`pkg-undone-*`, the tree the interrupted transaction left. Programs reach
snapshots through `userland/lib/rootsnap.c` (list, create, delete,
rollback, cancel, clone over `/dev/fsctl`); `cosmo-snap list` leaves the
ones they take (`pkg-*`, `be-*`) out unless given `--all`.

`init --selftest` grows checks for every new call (`proc_selftest` in
`init.c`; the full list is in `testing.md`): pipes with `dup`/`dup2`,
EOF and `EPIPE`; `spawn` of `echo` into a pipe and its status; `sh -c
"cd /tmp && pwd && exit 7"` for cwd inheritance and the status; a `cat`
blocked on a pipe killed with `SIGKILL` (137); `chdir`/`getcwd` with
`..` normalisation, `ENOTDIR`, `ENOENT`, `ERANGE`; `getppid() == 0`;
its own `procinfo` record; `klog_read`; `sysctl_get`; `fstat(0)` is a
character device and `isatty(0)`; and the hostile spawn requests (a
closed parent handle `EBADF`, a duplicate child slot `EINVAL`, a
non-executable file and a directory `EACCES`, a missing file `ENOENT`,
an empty `argv` `EINVAL`), `waitpid` with no children `ECHILD`,
`kill(999999)` `ESRCH`, `kill(pid, 0)` `EINVAL`, `dup2(h, 64)` `EINVAL`.

## The console's session

What the console shows after `/etc/rc` is `/sbin/cosmo-console`'s, a
shell script init runs with BusyBox ash (`/bin/sh /sbin/cosmo-console`:
init's spawn takes a program, not a script) in place of the console shell
when it exists (the console shell, `/etc/console-shell` or
`/bin/cosmo-sh`, still runs `/etc/rc`). It leads the console's session as the shell did, with the
same environment and `TERM=linux`, which is what the machine's screen and keyboard are
(docs/kernel/diagnostics/design.md, "The screen as a terminal").

- **The live system** (the root is in memory, not cosmofs): the welcome
  screen (`/bin/cosmo-welcome`), then `exec` of the console shell, as
  before. The image has no accounts to protect, and the harnesses drive
  its shell as they always have.
- **An installed system** (the root is cosmofs): root's password lives
  in `/etc/shadow` (0600), and `/etc/passwd` says `x`. A root without one
  (`*`, as every system before this had) is asked for one, once, with
  BusyBox `passwd` (SHA-512 crypt), before the first login. Then the
  login screen -- the release, the architecture, the machine's name and
  address -- and BusyBox `login`, again after each logout. A system
  installed before this, whose `/etc/passwd` held `root:*`, gets
  `/etc/shadow` made and `x` written at its first such boot.

The login shell reads `/etc/profile`, which on the console (no
`SSH_CONNECTION`) sets the prompt and path the console shell always had
and shows the welcome screen. `/bin/cosmo-welcome` clears the screen and
prints the CosmoOS logo with the machine's facts beside it, each read
from what any user may read (`uname`, `/proc`, `stty`, `ip`, `pkg`), in
colour on a framebuffer console (docs/kernel/diagnostics/design.md,
"The screen as a terminal").

Logging out (`exit`) brings the login screen back, so it no longer ends
the boot: `poweroff` does (init's SIGUSR2), from any shell that holds
PRIV_SYS_ADMIN. The scripts, not init, hold the policy so that no C is
added (CI's `cee-share`; userland has no CeeSafe yet); init's only part
is choosing `/sbin/cosmo-console` when it is there, which is how a
system upgraded from an older release, whose `/etc/console-shell` names
`/bin/sh`, gets the login too.

## The shell

### Structure (`userland/shell/sh.c`, one file)

```text
main           options (-c, -e), interactive loop (read(0) per line, prompt on handle 2) or script loop (fgets)
lex            line → tokens: WORD (quotes and escapes handled per character, $ expanded while lexing),
               PIPE, SEMI, AND_IF, OR_IF, LESS, GREAT, DGREAT, GREAT2 ("2>"), GREAT2AND ("2>&1"), END
expand_dollar  $VAR ${VAR} $? $$ $0-$9 $#; no splitting of results (recorded gap)
parse_pipeline tokens → struct pipeline { struct command cmds[16] }; command → words + redirs
run_line       walks the token list: pipelines separated by ; && || with skip logic, -e handling
               (AND-OR lists are LEFT-associative -- see below)
run_pipeline   assignments alone → variables; a lone builtin runs in-process (redirected through dup/dup2
               when it has redirections); otherwise spawn each stage with a three-entry handle map
builtin        cd pwd exit export unset set : true false wait . source
var_*          shell variables (a flat array of 64); export moves them to the environment
```

### AND-OR lists are left-associative

`A && B || C` is `(A && B) || C`, so a failing `A` skips `B` and then
**runs `C`**. `run_line` keeps one `skip` flag and recomputes it at
every operator from `g_last_status`, the status of the last pipeline
actually run -- which is the list's accumulated status, because a
skipped pipeline does not change it.

Recomputing at *every* operator is the whole of it, and the first
version guarded the recomputation with `if (!skip)`: once `&&` had set
the flag, the following `||` never looked at it, and `A && B || C` with
a failing `A` ran nothing at all. `/etc/rc.test`'s own verdict line is
that shape, so a failing run printed no verdict -- `SHTEST: FAIL n` was
unreachable and only the absence of `SHTEST: PASS` reported it. It was
found while proving that `thrtest` propagates its exit status, which is
what makes `FAILS` non-zero in the first place. `rc.test` now asserts
both branches of both shapes, in two-term lists that mean the same
thing under either parse.

### Running a pipeline

```text
run_pipeline(pl):
  nstage = pl->n; pids[nstage]
  prev_read = -1
  for i in stages:
     map = { {0, prev_read or 0}, {1, stdout}, {2, 2} }         (child slots 0,1,2 always given)
     if i < nstage-1: pipe(p); map[1].parent = p[1]; next_read = p[0]
     apply redirections: open files in the parent, override map entries; 2>&1 → map[2].parent = map[1].parent
     pids[i] = spawnvp(argv[0], argv, map, 3)
     close in the parent: the pipe ends and redirection files just passed (the child has its copies)
     prev_read = next_read
  for i: waitpid(pids[i], &st); $? = st of the last stage
```

Because the child receives exactly the mapped handles, the parent closes
its copies immediately after `spawn` and pipes reach EOF correctly. A
failed `spawn` (command not found) prints `sh: name: not found`, the
stage's status is 127, and the other stages still run (they see EOF).

Builtins that must affect the shell (`cd`, `export`, `exit`, ...) run
in-process only when they are the sole command; in a pipeline they run
in-process too (there is no fork), with their input/output redirected
by temporarily `dup2`-ing the shell's handles and restoring them: this
is what makes `pwd > file` work.

### Jobs, the terminal, and ^C

An interactive shell runs the terminal. At start-up `job_control_init`
does three things, and gives up on any of them failing -- a shell
started inside another shell's job has no terminal to take, and
commands still run, they just share the shell's group and its signals:

1. `setsid()`, unless it already leads a group. A session of its own is
   what makes this terminal *this* shell's.
2. `tcsetpgrp(0, getpgrp())`, which claims the terminal for the shell's
   own group.
3. `signal(SIGINT, SIG_IGN)` and the same for `SIGQUIT`. The shell is
   about to make each job the foreground group, and it has to still be
   here to print a prompt when the job dies of the interrupt.

Then every pipeline is one job and therefore one process group: the
first stage is spawned in a group named by its own pid and the rest
name that group, so `^C` interrupts the whole pipeline rather than
whichever stage happened to be reading. A foreground job's last stage is
spawned with `spawnvp_pgrp_fg`, which makes the group the terminal's
foreground before that stage's first instruction, once the group holds
every stage; a lone command is its own last. Handed over after the
spawn instead, the job could run first: an interactive ash asks
`tcgetpgrp` at its start, and finding the shell's group there it stops
itself with `SIGTTIN` (`docs/testing/flakes.md`, "ash history: the
nested shell stopped"). The shell still calls `tcsetpgrp` before waiting
(for a job whose last stage did not start) and takes the terminal back
afterwards; both calls may fail on a job that has already exited, and
neither failure changes what happens next.

(Until job control existed, nothing observable distinguished a per-job
group from the shell's own group. It does now: a background job is in a
group that is not the terminal's foreground one, which is what stops it
from reading the line the shell is waiting for.)

Worth saying plainly about the original signals unit: with no background
jobs, **nothing observable distinguished a per-job group from the
shell's own group** -- with
either, the terminal's foreground group contains the job, and `^C`
reaches it. The per-job group is here because it is what the group model
is for, and because the moment `&`, `fg` or `bg` exists the shell's
group and the job's must differ. The mechanism itself is tested on its
own (`signal-group`); the shell's use of it is not separately
observable, and no test pretends otherwise.

A job that died of a signal is reported (`sh: sleep: segmentation
fault`) rather than left to look like an exit status, except for
`SIGINT` -- the terminal has already echoed `^C` -- and `SIGPIPE`, which
is how the second half of a pipeline tells the first to stop.

### Jobs proper

`&` puts a pipeline in the background; `jobs`, `fg` and `bg` manage what
is running. A job is remembered by its process group and its stages:

- A job takes a **number only when it outlives the foreground** -- when
  it is backgrounded, or when it stops. Numbering every pipeline would
  print `[9]+ Stopped` on the ninth command of the session, which is not
  what a job number means.
- `^Z` stops the foreground job; the shell waits for **every** live
  stage to report stopped before it prints `[1]+  Stopped` and takes the
  terminal back. Returning on the first would hand the terminal to the
  shell while the other stages were still on their way to parking, and
  they would write over the prompt. `fg` hands the terminal over, sends
  `SIGCONT` to the *group* so every stage resumes together, and waits
  again; `bg` continues it without the terminal.
- A stopped foreground job is not reported as a death: `job_wait_foreground`
  answers `JOB_STOPPED` (128 + `SIGTSTP`, which is what `$?` is after a
  `^Z`) and the caller tests for it by name before calling
  `report_signal`.
- Background jobs are collected before each prompt with
  `waitpid(-1, WNOHANG | WUNTRACED | WCONTINUED)`, which is where a
  shell reports `Done` and `Stopped`.
- The shell ignores `SIGTTOU`, `SIGTTIN` and `SIGTSTP` as well as
  `SIGINT` and `SIGQUIT`. `SIGTTOU` is the load-bearing one: taking the
  terminal back after a job is done from the background, so a shell that
  did not ignore it would stop itself every time a job finished.

Without job control -- a non-interactive shell, or one that could not
claim a terminal -- `&` says so and runs the pipeline in the foreground
rather than pretending to background it.

### Line editing

An interactive shell reads its line in **raw mode** and draws it itself,
which is the only way to have arrow keys or history: in canonical mode
the kernel owns the line and hands it over only when it is finished.
Left and right arrows move the cursor, up and down walk a
thirty-two-entry history, `^W` erases a word, `^U` the line, `^A`/`^E`
jump to its ends, and `^C` abandons it and prompts again.

Three details are load-bearing:

- **An escape sequence is consumed whole, and an `Escape` that is not
  the start of one gives its next byte back.** A CSI sequence is
  parameter bytes, then intermediates, then one final byte in
  `0x40`-`0x7e`. Reading a single byte after `[` was right only for the
  four arrow keys and left the tail of everything else on the line, so
  Delete (`Esc [ 3 ~`) typed a `~`; the shell now reads to the final
  byte and ignores what it does not know. F1 to F5 of the machine's own
  keyboard are Linux's console's, `Esc [ [` and one letter, and go whole
  too. A byte that no CSI sequence
  can contain -- a control byte, Enter among them -- ends the sequence
  and is given back, so an unfinished `Esc [` cannot swallow the Enter
  that would have submitted the line. A byte after `Escape` that is
  not `[` is not part of a sequence at all, so it is handled as an
  ordinary keystroke -- `Escape` then `x` leaves an `x` on the line,
  where the first version silently ate it. The reads inside a sequence
  do block: with no `VTIME` there is no way to wait a moment for the
  rest and give up, so `Escape` alone waits for the next key. That is
  recorded as part of the `VTIME` gap rather than solved.
- **Typing at the end of the line echoes one character; only an edit
  that moves text about redraws.** A redraw is a carriage return, the
  prompt and the line, so redrawing on every keystroke would print a
  prompt per character -- and anything reading the serial log, the boot
  harness included, counts prompts to know when the shell is ready.
- **It falls back to a plain `read`** when the terminal cannot be put
  into raw mode: a script, a pipe, or a shell without job control. A
  shell that required a terminal would not be able to run `/etc/rc`.

The modes are restored before every command runs, so a job inherits a
cooked terminal and `^C` reaches it through the kernel as before. What
the shell does not know is the terminal's width, so a line longer than
the screen wraps in the terminal's own way and the redraw does not
account for it -- recorded rather than solved, because solving it means
tracking the cursor across rows.

### Input

Interactive: write the prompt to handle 2, `read(0, line, 1023)` (the
tty delivers one line, at most 1024 bytes per call; a longer typed line
arrives in pieces that run as separate lines, a recorded limit), strip
the newline; EOF (0 bytes) prints a newline and exits with the last
status. Script: `fgets` on the file. `-c`: the string is the whole
input.

### Errors

Syntax errors print `sh: syntax error near 'x'` and set `$? = 2`. A
command that cannot be spawned: 127 (not found) or 126 (not
executable). `-e` exits on any non-zero status outside `&&`/`||`
contexts.

## Utilities

Every utility follows the same shape: parse options by hand (a
`while (argc > 1 && argv[1][0] == '-')` loop; no `getopt` yet), do the
work with libc, `perror`-style messages `name: path: strerror`, exit 0
on success and 1 if anything failed. Buffers are 16 KiB stack arrays
for copies. `ls` sorts names with `qsort`. `cp -r`/`rm -r` recurse with
`opendir` (depth bounded by `PATH_MAX`). `mv` tries `rename`, falls
back to copy plus unlink on `EXDEV`. `ps` reads `procinfo` twice if the
first buffer was too small. `kill` accepts `-9`, `-KILL`, `-s KILL`.
`dmesg` writes the `klog` buffer. `sysctl -a` lists `sysctl.names` then
each value as `name = value`.

## ssh (roadmap M4)

The installed system's ssh server is dropbear (`ports/dropbear/README.md`),
a service `cosmo-install` writes (`/etc/svc/dropbear`): its host key is made
at the system's first boot and kept; logins are root's, by public key alone
(`/root/.ssh/authorized_keys`), into BusyBox ash -- on a pseudo-terminal
with job control when the client asks for one. The live image runs no ssh
server.

## netcfg (`userland/system/netcfg.cee`; roadmap M4)

DNS for user space without a resolver in the kernel. The kernel's DHCP
client holds each interface's lease (docs/kernel-services/network/design.md,
"The DHCP client"); `/dev/net/tapctl`'s snapshot lists the leases in its
lease section (netctl version 7). `/etc/rc` runs `netcfg` after the
services start: it waits up to 10 s (`--wait`) for a bound lease, prints
each bound one, and writes one `nameserver` line per distinct DNS server
the leases name to `/etc/resolv.conf` (`--resolv`), through a temporary
file renamed over it so a reader never sees half a file. musl's resolver,
which BusyBox's `wget` reaches through `getaddrinfo`, reads that file;
BusyBox's `nslookup` reads it too. No lease with a DNS server (an
interface configured from fw_cfg, or no DHCP server) leaves the file as
it was and exits 1. `netcfg show` prints the leases: state, address and
prefix, gateway, server, lease, T1/T2 and the time left, DNS servers,
and the host name a lease carries.

**IPv6** (netctl version 10). The name servers IPv6 routers name (RFC 8106)
follow the leases' in the file, one with a link-local address as
`fe80::1%eth0`; musl's resolver uses a file's first three. A network with
routers' servers and no lease that names one gets a file of theirs.

**While the machine runs** (NET-13). The service `netcfg`
(`/etc/svc/netcfg`: `netcfg --watch`, privileges `net sys_admin`) looks at
the leases every 30 seconds (`--watch S`) and writes either file only when
what the leases say has changed since it last looked, so that a file
edited by hand keeps the edit until a server says something new. A lease
that comes after `/etc/rc` stopped waiting is picked up the same way, and
one that ends leaves the files as they are. It polls because the control
device has nothing to wait on; a change of name servers is announced
hours before the old ones go, and half a minute is soon enough.

**The host name** (shell completeness S1). A lease whose server named the
machine (DHCP option 12, netctl version 8; the kernel keeps only a name of
letters, digits, `-` and `.`) names it here too: `netcfg` writes the first
held lease's name to `/etc/hostname` (`--hostname`), the same
write-and-rename way, and sets it with `sethostname`. `/etc/rc` applies
`/etc/hostname` with BusyBox's `hostname -F` before `netcfg` runs, so a
name a server gave once is kept by a later boot whose server names none,
and a name written there by hand is the machine's until a server names
another.

## syslogd (`userland/system/syslogd.cee`; shell completeness S2)

The system log: `/var/log/messages`, which outlives the boot, and as before
there was a file, the kernel's log. musl's `syslog(3)` -- BusyBox's
`logger`, and any program that logs -- sends each message as a datagram to
the unix socket `/dev/log` as `<PRI>Mmm dd hh:mm:ss TAG: TEXT`. The
`syslogd` service (`/etc/svc/syslogd`, `privileges none`, `restart
always`) binds it, and writes each message

- to the file, whole, as `2026-12-23T14:05:09Z FACILITY.LEVEL TAG: TEXT`,
  the time its own, in UTC;
- with `SYS_log` as `syslog: [FACILITY.LEVEL] TAG: TEXT`, cut to what one
  log line takes (199 bytes), so `dmesg` and the console show it.

Control characters are blanked in both.

**The file.** At a megabyte it becomes `messages.1`, the older ones move up
and `messages.4` is the last, so the log takes at most five. It is 0640,
root's. When it cannot be written (a full disk) the message still goes to
the kernel's log, and the file is tried again at the next one. Nothing syncs
it: what a crash loses is what the filesystem had not committed. On the live
system it is in memory, like everything there.

**The kernel's messages.** `klogd` (`/etc/svc/klogd`: `syslogd -k`) sends
them to `/dev/log`, and the file gets them as `kern.LEVEL kernel: TEXT`. It
is a process of its own because reading the kernel's log takes
`PRIV_SYS_ADMIN`, which a program that reads what anyone sends must not
hold. The ring has no sequence numbers, so it reads the whole of it every
two seconds, finds the last 2 KiB it had read, and sends what follows; if
they are gone, it says that some messages were lost. Debug lines are left
out, and so are the lines syslogd put there. syslogd writes a `kern` message
to the file alone: in the kernel's log it would come round again. A panic's
last lines are not in the file: nothing runs to write them.

**The audit log.** `klogd` also reads `/dev/audit`
(docs/kernel/security/design.md, "The audit log") every two seconds, and
writes the records with the time to `/var/log/audit` itself, a file kept as
`messages` is. They do not go through `/dev/log`, where any user could send
a line that looks like one. When `klogd` is restarted it tells again what the
kernel still has.

**Starting.** At its start it clears the path only of a socket node no one
is bound to (an earlier run's: a probe `connect` fails with `ECONNREFUSED`,
the one error that says so): a file there, a socket another `syslogd`
serves, or one the probe cannot judge (any other error) is refused and left
alone. Before that check it binds the abstract unix name `syslogd:`, the
inode of the directory holding the socket and its last component -- the
endpoint's identity, so every spelling of the path is one name -- held for
its whole life: a second start fails there (`EADDRINUSE`), so two starts
cannot both judge one node stale and the second unlink what the first has
just bound, and the name goes with the process however it ends. (Two
directories with one inode number on different filesystems share a name: a
start can be refused that need not be, never the reverse.)

With no privileges the kernel's rate limit for an unprivileged writer
applies to what it puts in the kernel's log, as to any process: a burst
past it is dropped there, and the next line that gets through says how many
were. The file has them all. The socket's node is 0666, so every account's
programs can log.

## Scheduled jobs and the clock

Two services the image carries but does not start: their definitions are in
`/usr/share/svc`, and one becomes a service when it is copied to `/etc/svc`.

- **crond** (`/usr/share/svc/crond`): BusyBox's, over the tables under
  `/var/spool/cron/crontabs`, one per account, which `crontab -e` edits
  (as root: nothing here is setuid). Each job runs as the table's account.
  What it prints goes to the service's log, `/var/log/svc/crond`; there is
  no mail.
- **ntpd** (`/usr/share/svc/ntpd`, `privileges sys_admin`): BusyBox's,
  against the servers of `/etc/ntp.conf`. It steps a clock more than a
  second off and slews a nearer one with `adjtimex`
  ([timer](../kernel/timer/design.md#steering-the-wall-clock)). It is not
  started by itself because the image cannot know which server its network
  wants asked; the file names pool.ntp.org until someone says otherwise.

## Accounts

BusyBox's `adduser`, `addgroup`, `deluser` and `delgroup` edit
`/etc/passwd`, `/etc/shadow` and `/etc/group`, as root. An account gets an
id from 1000 up, a home of its own under `/home` (made by `/etc/rc`), and no
password until `passwd` sets one; `login`, `su` and, with a key in its
`~/.ssh/authorized_keys`, ssh take it from there. It has no privileges
(`docs/kernel/security/design.md`), so it cannot do what root can, and it is
kept out of root's files by their modes. `sudo` has no counterpart: `su`
needs `PRIV_CRED`, which only root has.

## ip (`userland/system/ip.cee`; shell completeness S1)

`/sbin/ip` shows the machine's addresses, links, routes and
neighbours in iproute2's format: `ip a`, `ip addr`, `ip link`, `ip r`,
`ip route`, `ip neigh`, each with `show [dev] NAME` and `-4`/`-6`,
abbreviated as iproute2 allows. BusyBox's `ip` speaks only netlink, which
the kernel does not have; this one reads `/dev/net/tapctl`'s snapshot
(netctl version 8: the interface, route and neighbour sections, and the
lease section for which addresses are DHCP's, shown `dynamic` with the
lease's time left and `proto dhcp` -- while the interface still has the
lease's address and mask, and the default route the lease's router; an
address set by hand is shown static). It is the deliberate substitute until
netlink exists. IPv4 it only shows: a command that would change it is refused
with exit 2, and BusyBox's `ifconfig` and `route` configure (under
`PRIV_NET`). Its lines follow
iproute2's field for field and leave out what the kernel does not report
(qdisc, group, qlen, a link mode), as iproute2 does when a kernel omits an
attribute.

**IPv6** (netctl version 10; `docs/audit/2026-12-23-ipv6-addresses-report.md`).
Each address is shown with what iproute2 says of it (`dynamic`, `deprecated`,
`tentative`, `dadfailed`) and its two lifetimes; the routes a router gave as
`proto ra` or, for its networks, `proto kernel`, with the time left; the
link-local route once, through the default interface, which `ipv6_route` sends
every link-local destination to; and the neighbours. Here `ip` also changes
things, since nothing else does: `ip -6 addr add|del ADDRESS/PREFIX dev NAME`,
`ip -6 route add|del NETWORK/PREFIX|default [via ADDRESS] [dev NAME]`, and, not
iproute2's, `ip -6 addr auto on|off dev NAME`, whether the interface listens to
routers. A route's interface is found by its gateway when it is not named, and
`del` finds the rest of the route it is given. None of it is kept over a
restart; a line in `/etc/rc` or a service does that.
 Reading the snapshot takes `PRIV_NET`, as every netctl read
does, so an unprivileged `ip` is refused where Linux's would answer
(inventory).

## wifi (`userland/system/wifi.cee`; DRV-48)

`/sbin/wifi` shows the Wi-Fi adapters, what each has joined and the
networks they hear; `wifi scan` has the adapter listen on every channel
first, which takes a few seconds; `wifi join` joins a network and keeps
it for the next start.

    # wifi join Home
    Passphrase for Home:
    wifi: joined Home
    wifi: this network will be joined at every start (the service `wifi`)
    # wifi
    wlan0  3c:a9:f4:00:11:22
      joined Home, channel 36, -48 dBm
    NETWORK                           SIGNAL    CHANNEL  SECURITY
    Home                              -48 dBm        36  WPA2
    Cafe                              -80 dBm        11  none
    Office                            -85 dBm         1  802.1X (cannot be joined yet)

The kernel's Wi-Fi layer keeps both and tells them through
`/dev/net/wlan` as text (docs/kernel-services/network/design.md,
"Wi-Fi"); this program writes `scan` there, reads the state and prints
it, the strongest network first. Signal is in dBm: -50 is next to the
access point, -80 is two walls away. A name is printed as its bytes are,
since most are UTF-8, but a byte below 32 or 127 is printed as `?`: a
network's name is chosen by a stranger and must not move the terminal's
cursor. A network that keeps its name to itself is `(hidden)`. What the
kernel says cannot be joined by this version is marked. An adapter whose
chip has not been started yet has no address to show (its line is
`wlan0` alone): the first `wifi scan` starts it.

It needs root and the network privilege, as changing an interface does.
Exit status 0; 1 when there is no adapter or the scan or the join failed
(what was heard before is still printed); 2 for a usage error. When the adapter's
firmware file is missing from `/lib/firmware`, `wifi scan` says so and
the kernel's log names the file.

**Joining.** `wifi join NAME [PASSPHRASE]` writes `join` to the node,
with the name and the passphrase in hexadecimal, and the write returns
when the network is joined or will not be; what the kernel says of a
join that failed is put in words (the passphrase is not the network's,
the access point does not answer, no such network is in range). A
network that was not among those last heard is listened for first. One
that wants a passphrase gets the one on the command line, or the one
kept for it, or is asked for it on the terminal, which does not echo
meanwhile. A passphrase on the command line can be read by whoever may
list processes while the command runs; asked for, it cannot. `wifi
leave` leaves the network. Once the interface has a link, the kernel's
DHCP client configures it as it does a cable's
(docs/kernel-services/network/design.md): the interface is set up when
it is made, so no `ifconfig wlan0 up` is needed.

**Kept.** A network that was joined is kept in `/etc/wifi.conf`, which is
root's alone (mode 0600), the last joined first, sixteen at most:

    network 486f6d65 636f72726563742d686f727365
    network 43616665 -

a name and its passphrase in hexadecimal, `-` for none. The passphrase
is kept as it was typed, as other systems keep it: the kernel makes the
network's key of it at every join. `wifi forget NAME` takes a network
out.

**At a start.** `wifi up` joins the first kept network that is heard and
can be joined, looking three times before it gives up; on a machine
that keeps none, or has no adapter, it does nothing and says nothing.
The service `wifi` (`/usr/share/svc/wifi`) runs it once at a start. It
is one of the services the image carries and does not start; the first
`wifi join` that keeps a network switches it on, by copying it to
`/etc/svc` as a person would. While a network is joined the kernel's
station looks after it: one that goes away is joined again when it is
back. Not yet: moving to another kept network when the joined one stays
away, and a network that keeps its name to itself.

## nft (`userland/system/nft.cee`; containers)

Podman's network tool, Netavark, hands the rules of a container's network to
a program of this name. CosmoOS has no nftables. Of what those rules do, the
machine does most by itself: it translates what containers send, forwards
between its networks and answers their name server. So `nft` knows two
commands, the two that Netavark gives:

- `nft -j -f -` takes a JSON document from standard input, all of it or
  nothing. Rules that the machine keeps by itself are written down. A `dnat`
  rule publishes ports, which become forwards of the kernel's
  (`/dev/net/tapctl`): for everybody, or with `daddr 127.0.0.1` for the
  machine alone. That counts in the rule itself or in the rules that lead to
  its chain, when every way there asks for it. Ranges are taken, 64 ports in all, of which the kernel has
  room for 16.
- `nft -j list table inet NAME` shows what was written down, with the handles
  by which Netavark takes its own rules away again.

A rule that would do something else is refused, with what it was, and nothing
of its document counts: one that was kept and is not in force would be a
promise broken. That is so for networks that are to be isolated from each
other, for a port on one address of the machine's, for rules and chains that
drop (`vmctl filter` has the machine's firewall), and for any table but
`netavark`: the rules are read as Netavark means them, chains and all.

What is written down is in `/run/nft.state`, a line for each chain and rule,
replaced by a rename under a lock (`/run/nft.lock`). It lasts as long as the
kernel's forwards do, until the machine stops. When the kernel refuses a
forward, the ones made before it are taken back and the old state stays. A
container that goes without a word takes its network along, and the kernel its
forwards; so both commands first take the rules out whose forwards are gone,
and no port is given back that somebody else has by now.

`/etc/hosts` is in the base system since then: a container's own is made from
it.

## Mounting (shell completeness S6)

`mount` and `umount` are BusyBox's, over the Linux personality's
`mount(2)` and `umount2(2)` (docs/compat/linux/design.md, "Mounting"):
`mount -t cosmofs /dev/vdb /data`, `mount -t ramfs none DIR`, `mount -t
proc proc DIR`, `-o ro`, `umount [-f] DIR`, and `mount` alone listing
`/proc/mounts`. Each needs `PRIV_MOUNT`, as the native calls do. A device
is `/dev/NAME`, the name `lsblk` shows and `/proc/mounts` prints: the door
reads the name, and the file of it in `/dev` is not opened. BusyBox's
`LABEL=` and `UUID=` sources need its `volume_id`, which knows no cosmofs
(off: `FEATURE_MOUNT_LABEL`); so do loop devices, NFS and CIFS, and an
`/etc/mtab` (the mount table is `/proc/mounts`).

**`/etc/fstab`** is read by `mount -a`, which `/etc/rc` runs before the
services start; the image's lists nothing (the root is init's, from the
command line), and a line a user adds -- `/dev/vdb /data cosmofs defaults
0 0` -- is mounted at every boot after. `swapon -a`, right after it, takes the
lines of type `swap`. A line that fails is reported on
the console and the rest still mount. The installer copies `/etc`, so an
installed system starts with the same empty table.

**`lsblk`** (`userland/system/lsblk.c`) prints util-linux's default
listing from `/dev/blkctl`'s device list and `/proc/mounts`: each disk,
its partitions under it in table order (`|-`, and `` `- `` for the last),
size in powers of 1024, read-only, type and mount point (a second mount
point of the same device on a line of its own). It leaves out
`MAJ:MIN` (no device numbers here) and `RM`. BusyBox has no `lsblk`.

**`blkid`** (`userland/system/blkid.c`) prints util-linux's line per
device: `/dev/vda2: LABEL="cosmo-root" UUID="..." TYPE="cosmofs"
PARTUUID="..."`. It reads the device's first block through `/dev/blkctl`
-- of a cosmofs's two superblock slots the valid one (magic, version,
CRC32C) with the higher generation, as a mount chooses, for its label and
pool uuid; or a disk's GPT, accepted by the kernel's own `gpt_parse`
(`PTUUID`, `PTTYPE="gpt"`) -- and takes a partition's `PARTUUID` from the
kernel's partition list. A partition holding anything else shows its
`PARTUUID` alone; the ESP's FAT is not identified. BusyBox's `blkid`
knows no cosmofs and prints no `PARTUUID`, and opens `/dev` nodes this
kernel does not make.

**`mkfs.cosmofs [-L LABEL] DEVICE`** (`userland/system/mkfs.cosmofs.c`)
makes an empty single-device cosmofs with `/dev/blkctl`'s `FORMAT`, which
carries the label (up to 16 printable characters, no blank, quote or
backslash). A whole disk with registered partitions is refused, by the
tool and by `/dev/blkctl`: the partitions would stay over the new
filesystem, and the backup table would bring them back at the next boot. The installer names the root it makes `cosmo-root` the same
way. The three tools need `/dev/blkctl`, which is root's.

## Test script (`userland/etc/rc.test`)

Straight-line shell (no control flow exists): every check is a command
whose failure is detected with `||`:

```sh
echo hello | cat > /tmp/t1 || echo "SHTEST: FAIL pipe"
cat /tmp/t1 | cat | cat > /tmp/t2 || echo "SHTEST: FAIL pipe3"
...
false; test "$?" ...   (no `test`: use the utilities' own exit codes and `&&`/`||`)
echo "SHTEST: PASS"
```

Two sections depend on fixtures only the x86-64 build carries: the Linux
programs run through `sh /etc/rc.linux` only if `/boot/tests/linux/lxhello`
exists, else the script prints `LINUXTEST: skipped`; `vmctl probe` fails
without `/dev/vmm` and the script prints `HVTEST: skipped`. The harness
requires the `skipped` lines on AArch64 and forbids them on x86-64.

Since there is no `test` utility, checks compare through behaviour:
commands that must succeed carry `|| FAILS=1`, commands that must fail
carry `&& FAILS=1` (`rm` of a file that must not exist, `ls` of a
removed directory, `cat` of a missing file, `kill` of a bad pid), and
outputs are re-read with `cat` into the log where a person can see
them. The last line, `sh -c "exit $FAILS" && echo "SHTEST: PASS" ||
echo "SHTEST: FAIL $FAILS"`, prints the verdict; the harness requires
`SHTEST: PASS` in self-test builds. The exact sequence is in
`testing.md`.

## Interactive harness (`tests/boot/shelltest.py`)

Started by `run_boot_test.py` for normal runs (never for the panic
run): QEMU's stdin is a pipe; a thread follows the serial log; when it
holds one more `cosmo$ ` prompt than commands sent it writes the next
command from `COMMANDS` (`echo interactive-ok`, `ls /bin`, `ps`, an odd
`echo $((`, `pwd`, `cd /tmp && pwd && cd /`, `sysctl kernel.name`,
`dmesg`, `nosuchprogram`, `exit 0`) with a `\n`; the run must then end
through init's exit. Each command has patterns the log must contain
(`testing.md`); `run_boot_test.py` also requires `^interactive-ok$`,
`^init: shell exited with status 0`, `^init: CosmoOS userland, pid \d+`
and, in self-test builds, `^SHTEST: PASS`.

## Services (`userland/system/svc.c`)

Constitution section 55 asks for start, stop, restart, dependencies,
logging, a restart policy, resource limits and supervision, and says not
to reproduce systemd. What it describes is daemontools' shape, and that
is what this is.

**There is no service daemon.** One supervisor process per service, and
the state is in the filesystem. A central manager would need a control
channel, and when `svc` was built the two Unix answers to that -- a
named pipe and a unix socket -- were both things this kernel did not
have (`mknod` was not in `vnode_ops`, and sockets were AF_INET). The
unix-sockets unit has since built the second and the named-pipes unit
the first (`mkfifo`, and a FIFO in the shell test); `svc`'s shape
stands on its own reasons. Inventing a third would mean
building an IPC mechanism in order to build a service manager, which is
backwards. It also means a supervisor that dies takes one service with
it rather than all of them, and that `svc` is an ordinary program with
no privileged position: what it knows, `cat` can read.

```text
  /etc/svc/<name>        the service: key value lines, one per line
  /run/svc/<name>.pid    the supervisor's pid and start time, once the service has run
  /var/log/svc/<name>    the service's output and its supervisor's notes
```

A definition is `key value`, no sections and no expressions:

```text
  exec /sbin/thing -f        what to run (required)
  after net time             start these first
  restart on-failure         never (default) | on-failure | always
  retries 5                  give up after this many restarts (default 5)
  backoff-ms 100             wait this long, doubled each retry, capped at 5s
  user 1000                  and group, via COSMO_SPAWN_SETCRED
  root /srv/thing            confine it there (COSMO_SPAWN_SETROOT)
  mountns yes                a mount namespace of its own
  utsns yes                  a uts namespace of its own
  domain yes                 a process domain of its own
  limit-nofile 32            any COSMO_RLIMIT_* by name
  privileges net cred        keep exactly these privileges, drop the rest (M5)
```

`privileges` (roadmap M5) names the privileges the service keeps --
`mount`, `sys_admin`, `net`, `proc`, `cred`, `device`, or `none` -- and
svc spawns it with `COSMO_SPAWN_DROPPRIV` for the others; a name it does
not know fails the service. Without the line the service has the
supervisor's privileges. The installed system's `dropbear` service says
`privileges net cred`: port 22 and a session's `setgid`/`initgroups`/
`setuid`, nothing more (`docs/kernel/security/design.md` §1).

## priv (`userland/system/priv.c`, roadmap M5)

`priv` prints the calling process's privileges (the `privs:` line of
`/proc/self/status`). `priv [-d LIST | -k LIST] [-u UID [-g GID]] [--]
COMMAND [ARG...]` runs COMMAND without the privileges in LIST (`-d`), or
with only those (`-k`), optionally as UID/GID (`COSMO_SPAWN_SETCRED`,
which drops every privilege when no id stays 0), waits, and exits with
its status: 125 when priv itself fails, 127 when COMMAND cannot start.
LIST is comma-separated names or `all`. A child never holds what priv
lacks, so `priv -k all` inside a dropped process gives nothing back.

**A definition that is not understood fails the service**, and that
covers more than unknown keys. A typo in `root` or `user` would
otherwise leave a service running with more authority than its author
wrote down, and the file is the only place that authority is stated.
So: an unknown key is an error; a number that is not a number is an
error -- `user daemon` through `atoi` is uid 0, which makes a typo in
the one key that reduces privilege grant the most of all; a limit that
cannot be set stops the service rather than running it unrestricted;
and an unreadable definition is fatal to that service rather than a
default.

The same rule applies to reporting. `svc start` says a service started
only when it has seen it running or seen its supervisor finish having
run it -- reporting success without looking would make `svc boot` start
the dependents of a service that never ran. And more definitions than
`svc` can hold is a message naming the first one left out, not silence,
because which ones were dropped would otherwise depend on the order the
directory happened to be read in.

This is where the container primitives earn their place: a service is
confined by naming it in a file, and `svc` does no more than turn those
lines into the flags that already exist (`docs/kernel/security/design.md`
sections 1--1f).

### Supervision

`svc --supervise <name>` is the supervisor: it spawns the service, waits
for it, and decides. It writes its pid file only after the first spawn
succeeds, because that file is what `svc start` reads as "the service is
up" -- written earlier, a spawn that then failed would look like a
running service for as long as it took to fail. `svc start` spawns that and returns, so the
supervisor is reparented to init, which reaps it -- there is no fork
here, and none is needed.

A pid file is believed only for as long as it names the process it was
written for (USR-8, U14). `/run` is a ramfs init mounts at every boot,
so an earlier boot's files are not there to read; and the file holds
the pid and that process's start time from `/proc/<pid>/stat`, which
`svc` compares, then checks the pid is running `svc --supervise <name>`.
Before this, `kill(pid, 0)` was the whole test, and on an installed
system, whose `/run` was on the disk, `dropbear.pid` from the day before
named pid 13 -- `syslogd` at every boot -- and dropbear never started
again. The service's own pid, in `<name>.child`, is killed by `svc stop`
only while it is the live supervisor's child or has the recorded start
time.

The restart policy is bounded in both directions. `never` and a clean
exit under `on-failure` mean the supervisor exits with the service.
Otherwise it waits `backoff-ms`, doubles it each time up to five
seconds, and gives up after `retries` restarts, writing why. **A service
that dies instantly must not spin the machine**, which is what a
supervisor without a backoff and a limit does; and a supervisor that
gives up must say so where somebody will find it, which is the log.

`svc stop` is two kills, and their order matters. The supervisor goes
first, or it would see its service die and start another one -- killing
the service alone is a restart, not a stop. Then the service itself,
whose pid the supervisor records in `/run/svc/<name>.child` for exactly
this purpose.

It has ended when `svc stop` returns, or `svc restart` would start the new
one beside the old one, which still has the port and the files (USR-17). A
service has 30 seconds of its own after `SIGTERM`; then it is killed, and
`svc` says so. `svc start` waits for the service to be up or to have failed,
10 seconds at the most.

The supervisor does not do the second kill: it installs no signal handler, so
`SIGTERM` ends it where it stands, and `svc` removes the pid files.

### Order

`svc boot` reads every definition, sorts by `after`, and starts in that
order. A cycle is refused and named. A service whose dependency did not
start is not started either, and says which one -- a dependency that is
ignored when it fails is a dependency in name only.

Order here is *start order*, not readiness: `svc` knows a service is
running, not that it is ready to serve. Readiness needs the service to
say so, which needs a channel, which is the thing this design does
without. Where that matters the dependent must retry, which it must do
anyway on a machine where anything can restart.

Not done, and each for a reason: socket activation (there are no unix
sockets to activate on), a syscall filter per service (it would need a
name-to-number table in userland that nothing else wants yet), timers,
and any readiness protocol.

## The installer (`userland/system/cosmo-install.c`)

Roadmap M2. Non-interactive; everything through `/dev/blkctl`
(`docs/kernel-services/vfs/design.md`, "The block-device channel"). Its
partition tables are `install_table.cee`'s (CeeSafe, linked in and
host-tested): `--list`, the whole disk's new table, and `--free`'s edit of
an existing one; its file copy is `install_copy.cee`'s.

`--list` prints each device's name, disk, sectors, sector size and flags,
with each partition's type among the flags (`type=esp`, `ms-reserved`,
`ms-basic-data`, `ms-recovery`, `linux`, `linux-swap`, `linux-lvm`,
`cosmo-root` or `other`), then, indented, each disk's free stretches of at
least 1 MiB (`  free on DISK: sectors A-B (N MiB)`), so a line that begins
with a name is still a device.

1. List the devices. The source ESP is the partition flagged `BOOT` (the
   one the loader was read from); without one there is nothing to copy
   (exit 3). The target must be a whole disk, writable, not mounted, not
   the boot disk, 512- or 4096-byte sectors, with room for the ESP and a
   32 MiB root; one that already has a GPT header (either copy) needs
   `--force`.
2. Lay out the table with `gpt_build` (the kernel's own file, built for
   user mode): partition 1 the ESP type at 1 MiB, exactly the boot ESP's
   size; partition 2 the CosmoOS root type from the next MiB to the last
   usable sector. GUIDs are version 4 from SHA-512 over the 16
   `COSMO_AT_RANDOM` bytes and a counter. The table is parsed with
   `gpt_parse` from memory before anything is written.
3. Write the backup copy, then the primary (until the primary lands the
   disk has no table the kernel accepts), flush, `RESCAN`: the two
   partitions appear.
4. Copy the boot ESP to partition 1 sector for sector, unchanged. Its
   command line is signed with the kernel (verified boot, roadmap M5)
   and says `root=boot-disk`: the CosmoOS root partition on the disk the
   loader was read from, which is partition 2 once the installed disk
   boots (docs/boot/design.md, "Verified boot"). The installer writes
   nothing on the ESP and signs nothing, and so refuses (exit 3) an image
   whose signed command line says anything else (`kernel.root` is not
   `boot-disk`): that disk would not boot its own root.
5. `FORMAT` partition 2 as cosmofs named `cosmo-root` (what `blkid`
   prints; shell completeness S6), mount it at `/mnt/cosmo-install`,
   create `/dev`, `/proc`, `/tmp` (01777), `/mnt`, `/var`, `/var/log`, `/var/tmp` (01777, on the disk),
   `/var/lib/pkg`, `/boot`, and copy `/bin`, `/sbin`, `/etc` and, when
   present, `/usr` and `/var/db` (files with their modes, directories,
   symbolic links; device nodes, FIFOs and sockets are not copied).
   `/boot` stays empty: the boot archive is on the ESP. Since roadmap M6
   the image's package repository (`/boot/repo`, the boot archive's
   `repo/`) is copied to `/var/lib/pkg/repo` and the installed
   `/etc/pkg/repos.conf` names that directory, so `pkg` works on the
   installed system; the keys that verify it (`/etc/pkg/keys`) came with
   `/etc`.
6. `sync`, unmount, flush the disk, print the result.

Any failure after the table was written unmounts what it mounted and
wipes both copies of the table, so a failed install never leaves a disk
that looks bootable (`--free` puts the disk's own table back instead).

**`--free [--size SIZE]`** installs beside a disk's partitions rather
than over them (the owner's request, 2026-12-20: Windows on the same
disk). The disk must have a table the kernel reads (one without a table
is installed on whole, without `--free`); it must not be mounted, and is
`RESCAN`ned first, so a disk with anything open on it is refused before a
sector is written. `install_free_plan` reads both copies of the table raw
and finds the largest free stretch, each starting on 1 MiB, between the
usable range's ends and the partitions; the ESP (the boot ESP's size) goes
at its start and the root from the next MiB to its end, or to `SIZE` (`K`,
`M`, `G`, `T`, powers of 1024) from its start. Smaller than the ESP and a
32 MiB root, or than `SIZE`, is refused with the stretch's size. The two
partitions take the first two unused entries (their type all zeros), named
`EFI system partition` and `CosmoOS root`; each copy's entry-array CRC and
header CRC are computed again and no other byte of either copy changes,
so names, attributes and fields the parser does not read are kept, which
a rebuilt table (`gpt_build`) would lose. The edited table is parsed from
memory, and must give the old partitions exactly and the two new ones,
before the backup copy and then the primary are written. Steps 3 to 6
follow, with the ESP and root at their entry numbers. `--free` takes
`--encrypt`, not `--mirror` or `--force`.

The installed copy boots when the firmware starts its loader: on a disk
whose other ESP holds the firmware's default loader (Windows'), that
needs a boot entry, which the loader writes the next time it starts from
the live stick or the copy (`docs/boot/design.md`, "The boot entry"). A disk
with no free stretch gets one from `cosmo-shrink` (below), which
`--free`'s refusal names.

The installer writes no FAT, but for one file below: the ESP is the boot
ESP's bytes.

**`--encrypt`** (roadmap 1.2 B5; `docs/guide/encrypted-root.md`). Before
anything is written the installer asks for a passphrase twice on the
standard input, echo off (a mismatch is exit 3), draws the pool's uuid,
the 32-byte master key and a salt from `SYS_getrandom`, and seals the
master key into slot 0 with Argon2id at the defaults (64 MiB, three
passes; `userland/lib/keyslot.c`). Step 5's `FORMAT` is then
`FORMAT_KEYED` (one device, or both with `--mirror`: one pool, one master
key), which leaves the key loaded, so the copy runs as for a plain root;
the unmount wipes it. With **`--key-file`** slot 0 is a random 32-byte
key file instead, sealed with BLAKE2b, and written as `\cosmo.key` at the
root of every target's ESP (`fat_add_file`); the passphrase is slot 1.
The installer's copies of the key and the passphrase are wiped once
used.

## Shrinking an NTFS partition (`userland/system/cosmo-shrink.cee`)

Backlog USR-15 (the owner's plan, 2026-12-20): room for `cosmo-install
--free` on a disk Windows fills, made from the live system rather than
from Windows beforehand. `cosmo-shrink --check PARTITION` says what the
partition's NTFS volume can give up, or why it cannot shrink;
`cosmo-shrink --size SIZE PARTITION` shrinks the volume and its partition
to SIZE (rounded up to 1 MiB). A whole user program in CeeSafe; the
volume is `ntfs_shrink.cee`'s and the table `install_table.cee`'s
(`install_shrink_plan`), both host-tested.

No data moves. The volume shrinks only past its last cluster in use, as
`$Bitmap` records it, so `--check`'s smallest size is that cluster's end
rounded up to 1 MiB (a volume mkntfs made keeps `$MFTMirr` in its middle,
and so shrinks to about half; one Windows made, to its last file). What
changes is the volume's record of its own size, as ntfsresize changes it
when nothing needs relocating:

| Written, in this order | What |
|---|---|
| `$Volume` (record 3) in `$MFT` and in `$MFTMirr` | the dirty flag: Windows runs chkdsk at its next start, which also brings the root directory's cached sizes of `$Bitmap` and `$BadClus` up to date |
| the sector after the new last cluster | the boot sector's backup, with the new sector count |
| `$Bitmap`'s data | the bits past the new last cluster, to its new length, set (as Windows and ntfsresize leave them); the clusters `$Bitmap` no longer needs, clear |
| `$Bitmap` (record 6) | its length, ((clusters + 7) / 8 rounded up to 8 bytes), its allocation and its runs, cut to the clusters it needs |
| `$BadClus` (record 8) | `$Bad`: one hole the new length |
| sector 0 | the boot sector's sector count (the partition's sectors, less one, as Windows formats) |

Every sector is read and changed in memory, and the edited partition
table parsed, before the first write; a record is written with its next
update sequence number. Then the table: the partition's entry's last
sector in both copies, both CRCs computed again, the backup copy first;
then `RESCAN`.

It refuses: a volume that is not NTFS, or BitLocker's (`-FVE-FS-`); NTFS
other than version 3, or sectors other than the disk's; one marked
dirty; one whose journal (`$LogFile`) is not clean -- a client still in
its newest restart area without the clean flag, or chkdsk's `CHKD`;
Windows' journal replayed at its next start would write over what changed
-- which is Windows hibernated, shut down with Fast Startup, or crashed;
a `hiberfil.sys` in the root directory whose first bytes say `hibr` (as
ntfs-3g reads it); recorded bad clusters; a `$Bitmap` or `$BadClus` with
an attribute list; records not in one run; a size below what the volume
can give; and, for `--size`, a partition mounted, read-only or the boot
partition, or a disk with anything open on it (the `RESCAN` before the
plan is refused). Exit 0, 1 failed, 2 usage, 3 refused.

## First boot without a console (roadmap 1.3 R2)

The design note R2's acceptance names. A cloud boots a disk image it was
given, larger than the image, with a seed: a small disk holding cloud-init's
NoCloud files. CosmoOS takes from the seed the SSH key, the host name and
the network, and grows its root to the disk. The owner chose the shape on
2026-11-18: a prebuilt installed image that grows, and a seed read from ISO
9660 or FAT.

### The cloud image

`cosmoos-ARCH-cloud.qcow2` is an installed system, the disk
`cosmo-install` writes. `scripts/mkcloudimage.py` (`make cloud-image`)
makes it the way `make test-install` makes one: it boots the live image in
QEMU with a blank 256 MiB disk, runs `cosmo-install` onto it, checks that
the root has at least half as much again free as it holds (it holds about
20 MiB of its 190), powers off and converts the disk to QCOW2. `cosmo-install` is
unchanged: its ESP is the release's signed ESP byte for byte, its root is
`root=boot-disk`, `/etc/svc/dropbear` is written with an empty
`/root/.ssh/authorized_keys`, and `/etc/passwd` holds `root:*`. Nothing
specific to a machine is in the image: dropbear makes its host key at its
first start, which is on the machine, and there is no `/etc/hostname`.
Every machine made from one image shares its disk and partition GUIDs and
its pool's uuid, as cloud images of other systems do.

The GUIDs are drawn when the image is built, so the image is not
byte-reproducible, and `make release`'s set, which two builds must make
byte for byte, does not hold it. The release workflow makes it in a job
of its own (`cloud`, per architecture) from the published set's live
image, boots it with `tests/boot/cloud_test.py`, and the publish step
adds it to the signed `SHA256SUMS` beside the set.

### A disk that grew

The image copied to a larger disk keeps its GPT where it was: the primary
header at LBA 1 still points at a backup header that is now in the middle
of the disk. The kernel refused such a table ("backup header is not on the
last sector") and so registered no partition and found no root. It now
accepts a table whose primary's alternate LBA is **before** the last
sector and past the usable range, when the backup header there passes
every check a backup on the last sector passes (`gpt.h`'s `backup_lba`
says where it is), and logs `part: DISK: the disk grew after its partition
table was written (backup header at sector N of M)`. One whose alternate
LBA is past the end (a disk that shrank) or inside the usable range is
still refused. The partitions register as before, so `root=boot-disk`
finds its root.

Before it unlocks or mounts the root, `init` runs `cosmo-grow --table
ROOTDEV` (`userland/system/cosmo-grow.cee`, a user program in CeeSafe, in the boot archive and on the
root). It reads the root's disk's table and, when the table fits the disk,
does nothing and says nothing: every boot but the first on a larger disk.
Otherwise it rewrites the table for the disk's real size: the usable range
ends where a table for this disk ends, the backup entries and header move
to the last sectors, and the root partition, when it is the CosmoOS root
type and the last partition, ends at the new last usable LBA. Only a table
exactly as `gpt_build` writes it is rewritten (cosmo-install's, so the
cloud image's): `cosmo-grow` rebuilds it for its old size and compares it
with the disk byte for byte first, so nothing a rebuild would drop -- an
attribute, a name, another tool's layout -- is lost; another table is left
as it is (exit 3), and so is a disk that grew by fewer sectors than the
backup takes (the new backup would overlap the old). It writes the new
backup first and the primary last, so a crash between leaves the old
table, which the kernel still accepts; a crash during the primary's write
(33 sectors) can leave a table the kernel refuses, since it does not
recover from one copy (backlog BLK-11). Then it clears the old backup
header and `RESCAN`s; a refused rescan that leaves every partition
registered (one in use) means the new sizes apply from the next boot, and
one that leaves fewer is a failure. A root partition that is not the last
one keeps its size (the table is still moved), and `cosmo-grow` says so.
Whatever it says, the root is then mounted as it is.

### The file system grows

`init` mounts the root with `COSMO_MOUNT_GROW` (a writable cosmofs
mount's flag; any other refuses it). A pool of one member whose device is
larger than the member table says grows as the table loads: the member's
block count and the superblock's total become the device's (at most
`CFS_MAX_BLOCKS`, said when it binds), the new blocks are free in memory,
every bitmap chunk that holds one is dirty, and the mount commits before
it returns, so `df` and the disk agree from the first command. A crash
before that commit leaves the old size, which the next mount grows again.
The kernel says `cosmofs: member 0 grows from N to M blocks`. A member with
copies, a pool with spares and a pool of several members keep their size
(a line says why when the device is larger). On a root that already fills
its partition the flag changes nothing. The design is in the cosmofs
design, "Growing a member".

Growth does not depend on the seed: a cloud image booted without one still
fills its disk. An installed disk whose root already fills it is unchanged.

### The seed (`userland/system/cosmo-seed.cee`, `seed.cee`)

`/etc/rc` runs `cosmo-seed` after `mount -a` and before `svc boot`
(dropbear must find the key when it starts) and `hostname -F`. It reads
every block device `/dev/blkctl` lists that is neither mounted nor the
boot device, by sectors through `/dev/blkctl` (512-byte sectors, a larger
device sector read whole and cut), with no file system mounted. Both are
CeeSafe user code (`docs/build/ceesafe.md`, "User programs"): the program,
and `seed.cee`, the readers and the YAML, which the program and the host
test link through its C exports (`seed_probe`, `seed_file`, `yaml_*`; three
documents at once, one seed's layout, the last probed). The readers check
every offset, length, count and cluster number against the device and
their buffers before using it:

- **ISO 9660**: the volume descriptors from 32768 bytes (at most 32, to the
  terminator); a primary volume identifier of `cidata` (any case) makes it
  a seed. Names come from the Joliet descriptor's root directory when there
  is one, else from Rock Ridge `NM` entries, else from the ISO names with
  the version (`;1`) and a trailing `.` dropped and `_` read as `-` (an ISO
  name cannot hold `-`). Names compare without case. A root directory over
  1 MiB, a record shorter than 34 bytes or running past its block, and a
  file in several extents are refused.
- **FAT12, 16 or 32** (512-byte sectors): the type from the cluster count;
  the boot sector's label, or the root directory's volume label entry,
  `cidata`. VFAT long names (their checksum checked), else the 8.3 name;
  root directory only. A chain that leaves the cluster range, comes back on
  itself or ends before the file is refused; a FAT32 root directory is
  walked to at most 65536 entries, a directory's limit.

No seed: the cloud is asked, on a machine that is in one ("A cloud's own settings",
below); elsewhere `cosmo-seed` prints nothing, exits 0, and the boot is as before.
More than one: none is used, and one line names two of them. It reads
`meta-data`, `user-data` and `network-config`, each at most 64 KiB (a
longer one is not read, and said); a file holding a NUL is not read.

**The subset** (`seed.cee`). Block maps (a list may sit at its key's own
column), block lists (an item may be a map: `- to: default` with `via:`
under it), flow lists of scalars (`[a, b]`), plain, single- and
double-quoted scalars (`''`, `\n`, `\t`, `\\`, `\"`, `\/`), comments and one
leading `---`. Anything else -- a tab in the indentation, a block scalar,
a flow map, an anchor, alias or tag, a duplicated key, indentation that
belongs to nothing, a second document -- is a parse error: the file is
skipped with `cosmo-seed: FILE: line N: why`, and the boot goes on. At most
1024 lines and 512 nodes. Keys outside the table are named in one line
(`cosmo-seed: user-data: ignoring runcmd`) and ignored.

| File | Keys used |
|---|---|
| `meta-data` | `instance-id` (required: without it nothing is applied), `local-hostname` |
| `user-data` | only when its first line is `#cloud-config`: `hostname`, `ssh_authorized_keys` (a list) |
| `network-config` | `version: 2`, `ethernets`: each by `match: macaddress` or by the interface's name, with `dhcp4`, `addresses` (the first IPv4 CIDR; IPv6 skipped), `gateway4` or a `routes` entry whose `to` is `default` or `0.0.0.0/0`, with `via`, and `nameservers: addresses` (`set-name` is accepted and ignored) |

**Once per instance.** The host name and the keys apply when the seed's
`instance-id` differs from `/var/lib/cloud/instance-id` (or that file is
absent): the name (`user-data`'s `hostname`, else `local-hostname`) must
be letters, digits, `-` and `.`, at most 64, as the kernel keeps a DHCP
server's; it is written to `/etc/hostname` and `/var/lib/cloud/hostname`
(each written beside and renamed over) and set with `sethostname`. Each
key not already a line of `/root/.ssh/authorized_keys` is appended
(`/root/.ssh` 0700, the file 0600, at most 64 KiB). Then the instance id
is written, only if both applied (a failure leaves it unwritten, says
`instance <id> not recorded`, and the next boot tries again); a later boot
of the same instance says `instance <id> already applied`. `netcfg` does not apply a DHCP server's host name while
`/var/lib/cloud/hostname` exists. A failure with a system error (a write,
`sethostname`, a directory, `IPV4_SET`) is reported by `perror`, on the
standard error: errno is libc's `__errno_location`, a name CeeSafe does not
import; every other line is on the standard output.

**The network, every boot.** The interfaces come from `/dev/net/tapctl`'s
snapshot (its interface section; loopback and guests' taps are never
matched). An `ethernets` entry with an IPv4 address is set with
`IPV4_SET` (the network design, "A static address from user space"),
which stops that interface's DHCP client, with its gateway as the default
route's: `cosmo-seed: eth0 10.0.2.50/24 via 10.0.2.2`. An entry without an
address keeps DHCP, and says so unless `dhcp4` is true; an entry naming no
interface is said. Name servers (at most three, IPv4) are written to
`/etc/resolv.conf` the way `netcfg` writes it; `netcfg` rewrites the file
only from leases that name servers, so an interface left on DHCP whose
lease names them replaces it. The kernel keeps no address across a boot,
so this runs at every boot that has the seed; a seed removed later leaves
the machine on DHCP. `cosmo-seed` exits 1 when a seed was found and
something in it could not be applied, each said in its own line.

The seed must be a disk the kernel reads: a virtio, AHCI, NVMe or USB
disk. The kernel has no CD-ROM driver, so a seed a hypervisor presents as
a CD is not seen (`tools/mkseed.py` writes one to attach as a disk).

### A cloud's own settings (`metadata.cee`)

Amazon and Google attach no seed. Their machines ask a settings service at
169.254.169.254, by HTTP, for the instance's id, its host name, its owner's SSH keys and
its user-data. `cosmo-seed` does it when no seed is there.

**Which machines ask.** Only those whose firmware says that they are in a cloud:
`/sys/class/dmi/id` ([SMBIOS](../drivers/acpi/design.md)). Who answers at that address
decides who can log in as root, and on another network it is nobody's, or anybody's.

| Cloud | Known by | Id, name | Keys |
|---|---|---|---|
| Amazon EC2 | maker `Amazon EC2` | `/latest/meta-data/` | `public-keys/N/openssh-key` |
| Google Compute Engine | product `Google Compute Engine` | `/computeMetadata/v1/instance/` | the instance's `ssh-keys` and, unless it sets `block-project-ssh-keys`, the project's |
| DigitalOcean | maker `DigitalOcean` | `/metadata/v1/` | `public-keys` |
| OpenStack | product `OpenStack Nova` or `OpenStack Compute` | Amazon's paths | the same |

Amazon's service wants a token first (its version 2), which goes into every question
after it. Google's wants a header in each question and gives one in each answer; an
answer without it is not believed.

**What is applied** is what a seed's would be, by the same code, once per instance: the
host name (user-data's `hostname`, else the cloud's; one over 64 letters is cut at its
first dot), the keys, and `ssh_authorized_keys` of a `#cloud-config`. Every key is
root's: there is no other account on the system, and Google's name before each key is
not looked at. A key that ends some day (the browser's SSH button makes them) is left
out and said, because the file would keep it for good. The network stays DHCP's.

**All or nothing.** Everything is read before anything is applied. The first question is
asked again for 30 seconds, since the network may only now be up, and each may take 5. A
service that does not answer is one line, `cosmo-seed: Amazon EC2: no answer from its
settings service: ...`; the boot goes on, and the next one asks again.

`metadata.cee` makes the requests and reads the answers, which may have a length, come in
chunks or end with the connection; `cosmo-seed.cee` has the sockets. A cloud's answers are
held to what came, as a seed's sectors are.

### The proof

`make test-cloud` (`tests/boot/cloud_test.py`, both architectures) copies
the cloud image to a disk four times its size and boots it with a seed it
writes itself (`tools/mkseed.py`, ISO 9660 with Joliet, or FAT, no host
tools needed): the seed's static address, not the DHCP one, is the one
QEMU forwards SSH to; the harness logs in with the seed's key, and checks
`hostname`, and that `df /` is the disk less the ESP to within the
file system's own overhead. A second boot of the same disk applies
nothing again (the key is in `authorized_keys` once). A copy booted
without a seed reaches the installed system's console as today, its root
grown. The same disk then boots as a machine of Amazon's and of Google's, whose settings
service is a program of the test's: SSH works with the key that it gave.

## cosmo-key (`userland/system/cosmo-key.c`; roadmap 1.2 B5)

    cosmo-key list [PATH]
    cosmo-key unlock [--boot] DEVICE
    cosmo-key add [--passes N] [--memory KIB] [PATH]
    cosmo-key change [--passes N] [--memory KIB] [PATH]
    cosmo-key remove SLOT [PATH]
    cosmo-key bench [KIB [PASSES]]

The slots of an encrypted pool, through `/dev/fsctl`'s `KEY_*`
operations (`userland/lib/fskey.c`). `unlock` is init's (above). `add`
asks for a passphrase that opens the pool -- its master key is what the
new slot seals -- and the new one twice, and writes the first empty
slot; `change` rewrites the slot the current passphrase opens, with a
new salt and, if given, new Argon2id parameters; `remove` empties a slot
after a passphrase proves the asker can open the pool. The kernel checks
the master key it is sent is the mount's and refuses to empty the last
slot. A slot is sealed and opened in user space, by the kernel's own
ChaCha20-Poly1305 and BLAKE2b compiled for it; the master key is the one
secret that crosses to the kernel. Exit 0, 1 failed, 2 usage, 3 three
wrong passphrases (`unlock`).

## A key that the TPM keeps (`userland/system/cosmo-tpm.cee`, `userland/lib/tpm2.cee`; BOOT-9)

    cosmo-tpm enroll
    cosmo-tpm boot [DEVICE]
    cosmo-tpm renew

An encrypted root that starts without a passphrase, on the machine it was enrolled on and
while what is started stays the same.

**Enrolling.** `enroll` asks for a passphrase of the root's, which gives it the master key.
It draws 32 random bytes, seals the master key with them into a slot, and keeps them in
`/etc/cosmo-tpm.key` (0600), on the root that they open. It has the TPM seal the 32 bytes
(`TPM2_Create` under the owner's storage key, which the chip derives again each time)
with a policy: registers have the values that they have now, and register 11 is zero.
What the chip gives back goes to `\cosmo.tpm` on the ESP the loader was read from, with
those values. That file opens nothing by itself, and nothing on another machine.

**Renewing.** `/etc/rc` runs `renew`. Where the registers are not what `\cosmo.tpm` says, the
TPM did not open the root in this boot: somebody typed a passphrase, knowing that something
had changed. `renew` then has the chip seal the kept bytes for what was started now. So an
upgrade, or a new command line, asks once. It is also why the bytes are kept:
without them every such change would need `enroll` and a new slot.

**Enrolling again** draws new bytes, and the old ones do until all of the new is in its
place. The chip seals them before anything is written. They go to `/etc/cosmo-tpm.key.new`,
then the slot is written, then `\cosmo.tpm`, and then the file takes the old one's name.
Where `\cosmo.tpm` can't be written the old slot is put back. If the machine stops in
between, the next start asks for the passphrase, and `renew` finds in one of the two
files the bytes that open the slot, and finishes: `\cosmo.tpm` ends in the salt of the slot
that it is for, so an old one is known.

**The slot** is a passphrase's by its kind, with the least cost Argon2id has (one pass over
8 KiB for each lane), so the pool's format does not change and every kernel and tool that reads
version 14 reads it. The secret has 256 bits, so there is nothing to guess. It is known by its
two lanes, since every slot that `cosmo-key` and `cosmo-install` make has one: `cosmo-key
list` calls it the TPM's, and it does not count as a passphrase when the last one is to be
removed.

**Which registers.**

| Started with | Registers | What asks for the passphrase again |
|---|---|---|
| Secure Boot on | 7: its state, its keys, and the certificate the loader was let in by | Secure Boot off, other keys, a loader of another signer |
| Secure Boot off | 4: the loader; 8: the command line; 9: the manifest, the kernel, the archive | a change in any of them |

With Secure Boot on, the signature holds the rest: the loader starts only what its own key
ring signed. So an upgrade by the same signer goes on by itself. Without it, anyone could put
another loader on the ESP, so the files themselves are what counts. Register 4 also holds which
boot entries the firmware tried before the one that worked, so the start after an
install, when the loader has just made its entry, can ask once more. Without Secure Boot `enroll`
refuses when register 9 is zero, since nothing was measured then.

**Register 11** closes the door. All of this is worth nothing if a program can ask the chip:
the live image has the same loader, kernel, archive and command line as the installed
system, and a root shell. So init runs `cosmo-tpm boot` once in every boot, before anything that is
not in the signed archive, whether there is a root to unlock or not, and the last thing it does
is to extend register 11. From then on until the next reset the chip refuses.

**In boot**, a slot the TPM can't open is said in one line that ends `asking for a passphrase`,
with its reason: no TPM, no `\cosmo.tpm`, a file of another pool's, or which of the
things in the table has changed. Then `cosmo-key unlock --boot` runs as ever, and its exit
status is `cosmo-tpm`'s. A pool with no such slot gives no line.

**Limits.**

- The secret crosses the chip's bus in the clear. On a computer whose TPM is a chip of
  its own, someone with the right probe on the board can read it as it starts. A
  TPM inside the processor has no such bus.
- Whoever has the whole computer can start it: it unlocks, up to its login. The passphrase
  is what a thief of the whole machine lacks.
- On a mirror the file is on the ESP that was booted. A start from the other disk's asks for
  the passphrase, and is then the one that is known.
- `/etc/cosmo-tpm.key` opens the pool. It is as secret as the ssh host keys beside it: root's
  alone, and in every backup of `/etc`. `cosmo-key remove SLOT` makes it worthless.
- An older release that is properly signed counts as the same signer, unless its security
  version is below the machine's floor (`docs/boot/design.md`, "Older systems").

## Signed programs: `cosmo-programs` (`userland/system/cosmo-programs.cee`)

`cosmo-programs` says what may run now, and what from the next start if that was asked for;
`cosmo-programs signed` and `cosmo-programs any` ask (`docs/boot/design.md`, "Signed programs"). It writes
`\cosmo.run` through `espfile.cee`, as `cosmo-tpm` writes its files, and needs `PRIV_SYS_ADMIN`.

The lists of an installed system are in `/var/lib/programs`, one to a package under its name and the system's own as
`cosmoos` (`userland/lib/signedlists.cee`). The installer puts that there; `pkg` keeps the others; init gives all of them to the
kernel before it changes to the installed root, and says which were refused. `cosmo-upgrade` gives
the kernel the new system's before the first file changes, and keeps both, the old one as `cosmoos-before`, until
the last has: a machine that stops half way starts with files of both.

### The scripts that start the system

A root session with few privileges can write to `/etc`, and init runs what is there with all of them at the next start.
Where only signed programs run, these files must be in a signed list too (`userland/lib/signedfile.cee`):

| File | Who looks | When it is in no list |
|---|---|---|
| `/etc/rc` | init | it does not run: no service and no network, and the console is there to repair it |
| `/sbin/cosmo-console` | init | an installed system's console is `/bin/login` alone |
| each `/etc/svc/NAME` | `svc`, as it reads it | that service does not start, nor what comes after it |
| the script in a definition's `exec /bin/sh FILE` | `svc`, when the supervisor starts | the same |
| `/etc/rc.test`, which the self-test image has | `/etc/rc` | it never runs there, signed or not |

What counts is the content, not the name: a copy of a signed file is as good. So a service is switched on as before
(`cp /usr/share/svc/crond /etc/svc/`), and the installer's `/etc/svc/dropbear` is a copy of
`/usr/share/svc/dropbear`. A service of one's own comes in a signed package, with its definition under `/usr/share/svc`.

Each is looked at and then held: until its reader is done, nobody writes to the file. Another file can still be given
its name, so the reader gets the one that was looked at by its descriptor: the shell is told to run `/proc/self/fd/9`,
at each start of the service. A service with a `root` of its own that runs a script needs a `/proc` in there for that,
and the script is looked for outside. Not looked at are the
tables of `crond`, `/etc/profile` and root's own dot files, which the login shell reads, and settings
such as `/etc/fstab`: they name what runs or how, and what they name must be signed.

## Updating (`userland/system/cosmo-upgrade.c`; shell completeness S7)

`cosmo-upgrade` moves an installed system to another release without
reinstalling it, and back.

    cosmo-upgrade [--check] [--stop-after=STEP] DIR
    cosmo-upgrade [--check] [--stop-after=STEP] --fetch TAG|URL
    cosmo-upgrade --check
    cosmo-upgrade --rollback [--stop-after=intent|record|set]
    cosmo-upgrade --list | --status | --repair | --prune | --esp-check

DIR holds a release's boot set: `kernel.elf`, `boot.tar`, `cmdline` and
`manifest`, under those names or as the release assets name them
(`cosmoos-ARCH-kernel.elf`, ...), with the release's `SHA256SUMS` and
`SHA256SUMS.sig`. How it got there is the operator's
business: `wget`, `scp`, a mounted disk (S6), or `--fetch` (below). On v1.0.3 the files belong in `/tmp`
(ramfs): v1.0.3's cosmofs can lose a large file being written (the record
fallback, fixed since; `docs/kernel-services/filesystem/cosmofs/design.md`). The release's `cosmo-upgrade` runs the
upgrade: a v1.0.3 system has none, so the first upgrade is started with
the release's binary. It comes in `cosmoos-ARCH-cosmo-upgrade.cpk`, a
package of `sbin/cosmo-upgrade` and `sbin/cosmo-verify` signed with the
release key (`scripts/mkrelease.py`, `pkgbuild.py pack`), which v1.0.3's
`pkg install -n` checks against the key v1.0.3 shipped in
`/etc/pkg/keys`, writing nothing; BusyBox `tar` then unpacks the checked
file into `/tmp`. Nothing older than the package can check an Ed25519
signature on v1.0.3: its `pkg` is the only verifier it has. From v1.0.6
the package also carries `bin/cosmo-fetch`, for `--fetch` on a system
older than it (`COSMO_FETCH` names the copy; `userland/lib/fetch.c`).

### Every disk's ESP (PKG-11)

On a mirrored root (`cosmo-install --mirror`, roadmap 1.2 B3) each disk
has an ESP of its own, and booting from the other disk runs what its ESP
holds. The switches above write the booted ESP only (the one the loader
was read from, flagged `BOOT`). When an upgrade, a `--rollback` or a
`--repair` has finished with it -- before a rollback's reboot -- each
other disk holding a copy of the root (`COSMO_FSCTL_POOL_STATUS`), whose
partition 1 has the booted ESP's type and size, is made the booted ESP
sector for sector: only the sectors that differ are written, the disk is
flushed and the whole is read back. `/var/lib/cosmo-upgrade/esp-sync`
names the ESPs being written for as long as they are. A copy whose disk
is absent is counted and named; one that is a whole disk has no ESP and
is said to be one that does not boot by itself.

At every boot of a disk root, init runs `cosmo-upgrade --esp-check`:
each other disk's ESP is compared with the booted one in the files that
say what it boots -- `\EFI\BOOT`'s loader, `\cosmo`'s manifest and
loader, `\cosmo\be`, `\cosmo\prev`'s manifest and loader -- and one
that differs, or that `esp-sync` names, is reported with
`cosmo-upgrade --repair`, which copies the booted ESP over it. The
direction is the booted disk's: `--repair` makes the booted pairing
whole first, then copies it.

What an interruption leaves: the booted ESP's own states are the
switches' above. A copy cut short leaves the other ESP partly written,
`esp-sync` naming it, and the boot from the booted disk says so; that
disk does not boot reliably by itself until `--repair`. The copy is not
a switch of its own -- two failures at once, the booted disk lost while
its copy was being written, are not covered.

### Boot environments (roadmap 1.2 B4)

A boot environment is a snapshot of the root paired with the boot set it
ran on. It is what lets `--rollback` return the root as well as the set:
the packages `pkg upgrade` changed, the `/etc` files the newer release
added, the base system byte for byte. It is built on B1's snapshots and
its pending rollback (`docs/kernel-services/filesystem/cosmofs/design.md`,
"Rollback"); nothing in the loader or the manifest changes.

- **The pairing file, `\cosmo\be`** (`upgrade_be.c`): text, `cosmo-be
  1`, an `intent` line and up to eight `env NAME UUID SET` lines, where
  SET is the SHA-512 of a set's manifest (as the pending marker names a
  set) and NAME and UUID are a root snapshot's. The loader never reads it
  and nothing signs it; it only names, and what it names is checked: a
  snapshot by name with its uuid compared (the kernel checks a snapshot's
  identity, CF18), a set by reading and verifying it from the ESP. `\cosmo`
  gains one entry, still in its one sector.
- **The root's own record, `/var/lib/cosmo-upgrade/root-set`**: the set
  whose base system the root holds (its first line, all v1.0.8 reads),
  then `cosmo-root-set 2`, `release` (that set's kernel's build id) and
  `from` (the set the root was brought from); written by the base pass,
  by `cosmo-install`, and before an environment is taken when it is
  missing. A snapshot carries the record of its moment.
- **The record is checked, not trusted.** An older `cosmo-upgrade` moves
  the root without updating it: v1.0.7's, rolling forward after a newer
  one rolled back, leaves it naming the set rolled back to. So what the
  root holds is told from the root itself: the root holds a kept set's
  base system (the current one's, else `\cosmo\prev`'s) when every file
  and link that set's `boot.tar` puts outside `/etc` is there byte for
  byte, and none outside `/etc` that only the other set has (`/etc` is the
  operator's to change). When the files say and the record disagrees,
  `--list` and `--status` say so, naming both (and, when the record's
  `from` is the set the files are, that an older tool reversed the move);
  `--repair` corrects the record, with or without an intent; an upgrade
  and an environment rollback correct it before their snapshot. Files
  that are neither set's exactly decide nothing, and the record alone
  never refuses.
- **Upgrade.** Before anything is written: the room (the new `boot.tar`'s
  size and 1 MiB; else `not enough space on the root for the boot
  environment: about N KiB needed ..., M KiB free; nothing written`), then
  the snapshot `be-<release>` (the running build's id, a suffix when
  taken), named first in `/var/lib/cosmo-upgrade/be-taking` and that
  record removed once the switch pairs it: the next run deletes the one
  snapshot such a record names when it is unpaired and not held, and no
  other -- a `be-*` is never judged by its absence from a lost or
  rewritten `\cosmo\be`. Refused, with nothing written, while a rollback
  of the root is pending, when the root's files are `\cosmo\prev`'s base
  system and not the current set's (`--repair` first), and when
  `\cosmo\be` does not parse. No environment (and no `\cosmo\be`) when the current set's own
  `cosmo-upgrade` does not read the file (its binary lacks `cosmo-be 1`:
  v1.0.7 and older, which would refuse the ESP once rolled back to) or
  when the snapshot would raise a format-11 root to 12 that the new or
  current set's kernel cannot mount. The new
  `\cosmo\be` -- the environment paired with the current set, the intent
  the new set, at most `BE_KEEP` (2) environments -- is written to free
  clusters and switched in the same one-sector write as the set, so the
  pairing and the set move together. The environments let go are deleted
  after the switch.
- **Rollback.** When `\cosmo\be` pairs `\cosmo\prev`'s set with an
  environment the root still has: (1) the intent -- `\cosmo\be` naming the
  previous set -- in a one-sector switch of its own; (2) the root's
  pending rollback to the environment, the tree it replaces kept as
  `be-<release>` and paired at once with the current set in a switch of
  its own, so a crash before (3) leaves it an environment; (3) the set
  switch. No base pass and no pending marker: the root is replaced whole
  at the next mount, and `cosmo-upgrade` asks init to restart at once
  (`--no-reboot` does not), since what is written after (2) is in neither
  tree. A snapshot listing that fails other than `EOPNOTSUPP`, or a
  `\cosmo\be` that does not parse, refuses the rollback rather than
  falling back to the set alone. `--stop-after=intent|record|
  set` stops after each, for the tests. Without such an environment (a
  set installed by v1.0.7 or older, a root without snapshots) the
  rollback is the set and the base system, as before, and says so.
- **The rule for an interruption.** `\cosmo\be`'s intent says which
  pairing was meant; `--repair` restores it. First it finishes a run
  whose set switch is done and whose base pass is not (the pending
  marker), as running `cosmo-upgrade` again would. When the ESP's set is
  not the intent it checks, before anything moves, that `\cosmo\prev` is
  the intended set and verifies; when what the root holds (its files'
  set, its record's when they do not say) is not the intent it asks for the root's rollback to the intended environment
  (unless one is pending) and restarts; then the set alone is switched. Both mixed
  states boot -- the newer kernel on the older root (killed after the
  record) and the older kernel on the newer root (the root's rollback
  withdrawn or refused) -- because consecutive releases read each other's
  roots; `--repair` ends them. A rollback a mount refuses (no room: backlog
  CFS-20) is said at boot by init and by `--status`.
- **The operator's files.** At the first boot after an environment
  rollback, before any service, init runs `cosmo-upgrade --after-rollback`:
  B1's `cosmo-snap diff` of the environment and the tree it replaced, and
  every regular file added or changed under `/root`, `/home` and
  `/var/log` copied from that tree to `/var/lib/cosmo/rollback/<its
  name>/`, once (`.done`, written only when every one is). A file that
  cannot be copied, or a diff that fails, leaves `.done` unwritten and
  init does not report the boot complete, so B1's hold stays on the
  replaced tree and the next boot tries again. Nothing else is preserved.
- **Retention.** An upgrade keeps the newest two environments;
  `--prune` deletes any beyond them (a held one stays); the hold B1 puts
  on the tree a rollback replaced keeps it until that boot completes.
  `--prune` on a `\cosmo\be` that does not parse writes it again, empty,
  and deletes nothing.
- **`--list`** shows the environments, which set each pairs with, and
  whether its snapshot is on the root; `--status` adds the pairing and a
  pending rollback.

`cosmo-snap list` leaves `be-*` out unless given `--all`; `cosmo-upgrade
--list` is where they are shown.

### Fetching (roadmap 1.1 P6)

`/etc/cosmo-release.conf` names the release index, `url
https://ceesafe.github.io/CosmoOS/releases` (the default when the file is
absent), and may add `pin sha256:HEX`. The release workflow publishes each
release's set there (`.github/workflows/repository.yml`,
`scripts/publish-repo.py`): `TAG/SHA256SUMS`, `TAG/SHA256SUMS.sig` and the
files under their release names, and `LATEST` (`tag: TAG`, `published:
T`). Everything is fetched through `/bin/cosmo-fetch` (the certificate
checked against the CA bundle, same-origin redirects only):

- `--fetch TAG` (or a URL of such a directory) fetches into
  `/var/cache/cosmo-upgrade/TAG/`: `SHA256SUMS` and its signature first,
  verified against the ring before anything else is fetched (a refusal
  is exit 3, `nothing more fetched, nothing written`); then the four set
  files, each resuming a cut transfer and checked against `SHA256SUMS`
  (fetched once more from the start if a kept part does not match); then
  the upgrade proceeds as for `DIR`, every check made again. A completed
  upgrade removes the fetched files; `--check --fetch` keeps them.
- `--check` alone fetches `LATEST` and compares its tag with the running
  kernel's build id (the last word of `/proc/version`, `git describe`'s
  `vX.Y.Z[-rcN][-N-gHASH]`): `TAG is newer than this system's ID ...:
  cosmo-upgrade --fetch TAG`, or `this system's ID is up to date: ...`.
  Both exit 0; a build id that is not a release's is said so.

The index is GitHub Pages rather than GitHub's release assets or its API:
an asset's URL redirects to another host, which `cosmo-fetch` refuses,
and the API is rate-limited without a token. Pages serves the files at
one stable HTTPS URL, and its publication needs no secret but the release
key.

### Trust

Before anything of the release is used, its `SHA256SUMS` is checked
against `SHA256SUMS.sig` and the running system's key ring,
`/etc/pkg/keys`, the same trust root as `pkg` (PK9; `relsig.c`). The
signature is the `COSMOSIG` trailer of `scripts/modsign.py` on its own (88
bytes: signature, key id, version, algorithm, magic) over the file's
bytes; `make release` signs each architecture's `SHA256SUMS` with the
build's key, and the release workflow signs the published one, which
joins both, with the release key. The four files are then checked against
the lines `SHA256SUMS` gives `cosmoos-ARCH-<name>`; a missing signature,
a key outside the ring, a bad signature and a file that does not match
are each refused, exit 3. `cosmo-verify FILE SUMS SIG` is the same check
for one file, by its base name. Then the manifest is checked against the
ring: its size, the `COSMOSIG` trailer, a key in the ring, the Ed25519
signature, the magic, version and file names, and each file's size and
SHA-512. The loader is not in the manifest. It travels inside `boot.tar`
(`efi/BOOTX64.EFI` or `efi/BOOTAA64.EFI`, since S7), so the signature
covers it too. A release whose archive carries no loader is refused. Any
refusal exits 3 and leaves the ESP and the root untouched. To trust another
key, the operator puts its `.pub` file in `/etc/pkg/keys`. The upgrade
adds the new release's own key (its `etc/pkg/keys/`) and removes none, so
a rollback still verifies against the keys that signed the previous set.

The loader is a second, separate check. At boot the new loader verifies
the new set against the keys compiled into it, and it boots nothing else.
So before writing, `cosmo-upgrade` also checks that the new loader trusts
the key that signed its own set and the key that signed the current set,
which it starts between the two switches; `--rollback` checks that the
loader the firmware starts trusts the key that signed `\cosmo\prev`. The
loader's ring is a table of `{ id, pub, name }` (`kernel/keyring.h`) with
revoked keys refused at build time, so an 8-byte id in the loader image
followed by a public key that verifies the set's manifest is that key in
its ring. A loader that fails either check is refused, exit 3.

One run at a time: `cosmo-upgrade` holds an abstract unix socket name
for its life (as syslogd does), and a second run is refused, exit 3. Two
runs would each plan the FAT from their own copy and hand out the same
free clusters. The kernel drops the name however the process ends, so a
killed run leaves no lock behind.

### The ESP: FAT32 through `/dev/blkctl`

Nothing on an installed system mounts FAT. `cosmo-upgrade` carries a
small FAT32 reader and writer (`upgrade_fat.c`) over the raw sectors of
the partition flagged `BOOT` (the one the loader was read from). It
refuses anything but FAT32 whose sector is the device's sector, and it
updates both FAT copies (or the active one when mirroring is off) and the
FSInfo free count. The ESP is not mounted (V38), so `blkctl` writes to
it while the root, a sibling partition, is mounted.

The loader reads fixed paths, `\cosmo\{kernel.elf,boot.tar,cmdline,
manifest}` and `\EFI\BOOT\BOOTX64.EFI`, and it has no fallback. So the
replacement is a switch, never an overwrite. The layout it keeps:
`\cosmo` holds the set, the loader that set came with
(`\cosmo\BOOTX64.EFI`) and `prev`; `\cosmo\prev` holds the previous set
and its loader; `\EFI\BOOT\BOOTX64.EFI`, the one the firmware starts, is a
copy of one of them in clusters of its own. A set's loader moves with the
set, in the same sector write, so no interruption can lose it. (The first
version kept only `\EFI\BOOT`'s copy: an upgrade stopped after its loader
switch and run again swept v1.0.3's loader away, and `\cosmo\prev` then
held the new one. The acceptance test found it.)

1. **Sweep.** Clusters marked allocated but reachable from no directory
   (left by an interrupted run) are freed. Entries holding a reserved or
   bad-cluster value (`0x0FFFFFF0` to `0x0FFFFFF7`) are left alone.
2. **The set's own loader.** On an ESP no upgrade has touched, `\cosmo`
   has none: a copy of `\EFI\BOOT`'s is written and its entry added to
   `\cosmo`, one sector write. The loader ignores the extra file.
3. **Drop the old `\cosmo\prev`.** Its entry is marked deleted, one sector
   write, and the sweep frees its clusters. Three sets need not fit.
4. **Write.** The new kernel, archive, command line and manifest, the
   new loader twice (the set's copy and `\EFI\BOOT`'s), and a new `prev`
   directory cluster whose entries name the current set and its loader:
   all in free clusters, then the FAT chains (both copies), then FLUSH.
   Nothing reachable has changed yet.
5. **Switch the loader.** `\EFI\BOOT`'s 32-byte entry is rewritten in
   place to name its new copy, one sector write, then FLUSH. The loader
   comes first because the new loader boots the old set (the boot code is
   unchanged since v1.0.3, and the check under "Trust" has found the old
   set's key in its ring), while the old loader cannot verify a set signed
   by a key it lacks.
6. **Switch the set.** A pending marker, `/var/lib/cosmo-upgrade/pending`,
   is written on the root naming the new set (its manifest's SHA-512).
   Then one sector write to `\cosmo` changes its four file entries and
   its loader's entry to the new clusters and adds `prev`, naming the new
   `prev` directory. Then FLUSH. This is the commit point.
7. **Sweep** again (the old `\EFI\BOOT` copy goes, a copy of it lives in
   `prev`), FSInfo gets the free count, the root pass runs (below), and
   the marker is removed.

An interruption anywhere leaves the old set, the new loader with the old
set, or the new set. Each of them boots verified. The argument rests on
a one-sector write being atomic, as the interfaces this system drives
provide (virtio-blk, NVMe, AHCI write a sector whole). `\cosmo`'s entries
must therefore share one sector, as `mkimage.sh`'s layout gives (8.3
names with the lowercase flags, no long-name entries, one cluster; eight
entries of the sector's sixteen). An ESP laid out otherwise, or with
unknown entries in `\cosmo`, is refused before writing.
`--stop-after=written|loader|set` ends the run after that step, exit 4.
It is how the acceptance test interrupts an upgrade (below).

A run that finds the marker naming the current set finishes the run that
wrote it instead of starting another: it makes `\EFI\BOOT`'s loader the
set's own if it is not, runs the root pass from `\cosmo\prev` to the
current set, and removes the marker. A rerun with the same DIR after the
set switch does the same, since the set is already current. Without the
marker a rerun of `--rollback` interrupted between its two switches would
go forward again.

`--rollback` is the same switch in the other direction. It verifies
`\cosmo\prev` against the ring, writes a new `prev` directory naming the
current set and its loader, writes the marker, switches `\cosmo` to the
previous set and its loader, and then finishes. The set goes first when
the loader the firmware starts trusts the previous set's key (rolling
back from a newer build to v1.0.3). Otherwise, when `\cosmo\prev`'s own
loader trusts the current set's key (rolling forward again from v1.0.3,
whose loader lacks the newer key), a fresh copy of that loader becomes
`\EFI\BOOT`'s first, as in an upgrade. When neither holds the rollback is
refused, exit 3. Finishing is a fresh
copy of the previous loader for `\EFI\BOOT` (when it is not that loader
already), the sweep, the root pass. A
second rollback goes forward again. A rollback to a release without
`cosmo-upgrade` (v1.0.3) removes `/sbin/cosmo-upgrade` with the rest of
the newer base system, so the second one is run with the newer release's
binary, fetched as for the first upgrade. If `\cosmo\prev` cannot be read while a
root pass is pending, the run fails and the marker stays.

### The root: the base system

The installed root holds a copy of the boot archive's `bin/`, `sbin/`,
`etc/` and `usr/` (the installer copied the live system, which the kernel
populated from the archive, `ramfs_populate_boot`), and its `repo/` at
`/var/lib/pkg/repo`. After the set switch, `cosmo-upgrade` brings the root
from the old archive to the new one. The old archive is the
`\cosmo\prev\boot.tar` it just moved, checked against its manifest
first. The rules:

- `bin/`, `sbin/`, `usr/`: each file and link of the new archive is
  written to a temporary name beside its target, `TARGET.cosmo-upgrade`,
  and renamed over it. The name is the tool's: one an interrupted run
  left is replaced by the next. A
  file keeps its existing mode; a new one gets the mode the kernel gives
  that archive path (0755 under `bin/`, `sbin/`, `usr/bin/`, `usr/sbin/`,
  `usr/libexec/`, else 0644). A path the old archive had and the new one
  lacks is removed.
- `etc/`: configuration. A file still holding the old archive's bytes is
  replaced. A file the installer or the operator changed (for example
  `/etc/passwd`, `/etc/pkg/repos.conf`) is kept, and the new version is
  written beside it as `FILE.new` when it differs. `FILE.new` is the
  tool's too: an earlier run's is replaced by this release's version. A
  new file is added. Nothing in `/etc` is removed.
- `repo/`: `/var/lib/pkg/repo` becomes the new archive's repository, so
  `pkg update && pkg upgrade` then upgrades the installed packages from
  it. Their index is verified against the same ring.

Everything else on the root (`/root`, `/home`, `/var` apart from the
repository, the package database, files the operator made) is left
alone. The pass converges, so an upgrade interrupted between the set
switch and the end of the root pass is finished by running it again (the
marker, above). Meanwhile the system boots: the new kernel runs the
static binaries of either release.

`--rollback` runs the same pass from the current archive to the previous
one, so the base system and the repository return with the boot set.
Packages that `pkg upgrade` changed stay changed: a package upgrade
cannot be rolled back (`docs/pkg/invariants.md`). The sizes fit: a release
set is about 16 MB, the ESP 64 MiB.

## Security

Programs are uid 0 like everything else so far. The shell passes only
the handles a child needs. Paths from the command line go to the kernel
which validates them. Nothing in userland trusts input length: the
shell's line is bounded (1024, the tty's limit), words are bounded by
the line, the argument vector by `ARG_MAX`.

## Future extensibility

- Control flow, functions, globbing, command substitution in `sh`
  (the parser produces a tree already; `expand.c` gains word splitting
  and pathname expansion; `$(...)` needs a pipe and a spawn of `sh -c`).
- Services in init: a directory of service descriptions, dependency
  order, restart policy, a control socket; `init` becomes the
  supervisor and `getty`/login appear with users.
- `userland/networking/`: `ping`, `ifconfig`, `nc` on the libc socket
  API; `dhcp` when the kernel has UDP broadcast on eth0 configured.
- Ports (section 48) bring real coreutils; the hand-written ones remain
  the rescue set.
