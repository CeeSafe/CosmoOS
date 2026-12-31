# History: subsystem units (section 68 reports)

One entry per unit chosen from the deferred-work inventory
(`docs/audit/2026-09-deferred-work-inventory.md`) and built through a
section 68 report (`docs/audit/next-subsystem-*.md`), plus the lockdep
milestone that followed (PRs #302-#308). Entries moved here verbatim from
the README's former Status section; a new unit adds its entry at the end.
See the [history index](README.md).

- **A wake that preempts** (`docs/audit/next-subsystem-wake-preempt.md`).
  Every wake in the kernel happens under an interrupt-disabling spinlock,
  and `spin_unlock_irqrestore` re-enables preemption *before* interrupts,
  so the documented preemption point at `preempt_enable` never fired for
  a same-CPU wake: a woken higher-priority thread ran at the next tick,
  up to 4 ms later, at all fifty-three wake sites. `preempt_point()` is
  the same four-condition predicate at the other moment it can become
  true, called from each architecture's `arch_irq_restore` after the
  enable -- invariant S8's fourth point, covering the wait-queue wakes,
  the thirteen direct `sched_wake` callers and the bare interrupts-off
  regions alike, with no change at any unlock. Three kernel tests read
  the waker's flag from the waiter's first statement (the waiter now
  runs 20-77 µs after the wake, before that statement), and a debug
  sysctl whose *read* is the system call under test shows a wake made
  inside a call preempting before the call returns -- read, because this
  kernel's sysctl is read-only, one of the as-built differences the
  report records. Proved by removing the point (all four fail on both
  arches), placing it before the enable (the same), and putting it in
  the unlock only (exactly the bare-region test fails). **Then the
  decision milestone 8 left**: the network worker ran at 40, below
  default, which is why `net-bench` delivered 512 of 10 000 UDP sends on
  every boot; five boots per setting per architecture under the report's
  rule vetoed 31 (the worker preempting its feeder collapses the one-flow
  TCP figure, and one x86-64 boot hung with the feeder starved -- a
  latent spin now on the inventory) and chose the default: every TCP
  figure within the old spread or above it, and 9 300 to 10 000 of
  10 000 delivered.

- **A hang that names its program counter**
  (`docs/audit/next-subsystem-lockup.md`). The wake-preempt unit's
  measurement found a hang it could not diagnose -- the network worker
  one priority above its feeder, one x86-64 boot in five stopped in
  `net-steer` with the worker `running` for eight seconds -- and the
  watchdog's dump carried everything about that CPU but where it was.
  The kernel had the answer every tick and discarded it. Now every tick
  stores the interrupted PC and its time (two stores), and on request
  every other online CPU records its own frame and stack into its own
  per-CPU buffer, in its own handler, with no lock and no printing: an
  NMI on x86-64 (a new LAPIC delivery mode, answered on the paranoid
  path with any registered handler still dispatched), the ordinary
  `IPI_SAMPLE` on AArch64, where a CPU with interrupts masked is
  reported as "no answer, last tick N ms ago" rather than guessed at.
  One reporter at a time, claimed with a compare-and-swap and never
  spun for; one total wait bound. The scheduler dump prints each CPU's
  tick sample and age and a live `run_ms`; the self-test watchdog prints
  every CPU's sample. Two detectors run from the tick -- a soft lockup on
  a CPU's own tick (no switch while something is runnable) and a hard
  lockup seen by the next online CPU in the mask (no tick), each once per
  episode -- and the harness forbids a real report and symbolises a
  report's addresses with the kernel ELF. Seven kernel tests (a spinner
  in a known function whose sampled PC must lie in it; through an
  interrupt mask with the outcome stated per architecture; the
  single-reporter rule; both detectors at a lowered threshold; the quiet
  control) and a host test of the watcher rule over masks with holes,
  every one bug-proofed by injection. Found by building: an AArch64 leaf
  function had no frame record at `-O1`, so a walk from inside one
  skipped its caller -- the AArch64 kernel now keeps leaf frame pointers;
  and a CPU with interrupts masked cannot acknowledge a TLB shootdown,
  whose waiter panics after a second. Then the spin: with the worker's priority overridable from the command line, the hang reproduced on the seventh boot at 31 and the dump named it in one block -- eight samples of the worker, every one in its wait condition or its dequeue, none in a packet: the receive queue's count said non-empty over a list that was empty. The cause was a second enqueue of an mbuf already on the queue, from the reorder test's loopback filter (a held copy in a plain global that two CPUs could both take), which cut the list behind it; at priority 32 the spinning worker had gone unnoticed -- one boot in five burning a CPU since that test landed. Fixed at the stack (a queued mbuf is refused a second enqueue, counted and said once; `net-mbufq-double`) and in the test (its state under a lock). Five boots at 31 on each architecture: no hang. The five-boot check at 31 then found a second, older hang -- the keepalive test black-holing the handshake's last segment before the worker had sent it, leaving its server in `accept` forever -- fixed by waiting for the passive side to be established. Ten boots at 31 after both fixes, five per architecture: no hang.

- **A read that fills its buffer, and an error that reaches close**
  (`docs/audit/next-subsystem-file-path.md`). The audit's two MEDIUM
  findings on the file path, still as found: `read` returned at most
  1 KiB per call through a stack bounce sized to a console line (a
  64 KiB read was sixty-four system calls, and the Linux personality
  inherited it), and `close` could not report a write-back error (the
  last-reference write-back dropped its result; the vnode's release
  dropped the pages themselves, uncounted). Now the bounce is sized to
  the request -- the stack for a kilobyte and less, the heap above it
  up to 64 KiB, degrading to the stack chunk when the heap refuses --
  one object call per read, so a pipe or tty keeps its semantics and a
  file fills its buffer; both personalities share it. A write-back
  failure is recorded where it is seen, by the page cache's own sync
  under its own lock; each file open at the time is told once, by
  `fsync` or by `close` (a `flush` hook on the I/O object type, called
  before the handle's reference goes; the handle closes regardless);
  a named file's pages dropped at its vnode's release are counted and
  said once, an unlinked file's neither written back nor counted --
  the rule `cosmofs-reserve`, which fills a disk and unlinks, decided.
  Seven kernel tests on cosmofs over the RAM block device with the
  block fault injection scoped to the test thread, each bug-proofed by
  injection, a user-mode read that fills 64 KiB in one call, and the
  audit's missing read/write bandwidth benchmark: the object path reads
  a ramfs file at 44 MiB/s with 1 KiB requests and 317 with 64 KiB on
  x86-64, the whole syscall from user mode at 38 and 110 (PR #138).

- **A guard that is proved, not assumed**
  (`docs/audit/next-subsystem-hardening.md`). The kernel's guard on its
  own access to user memory -- `stac`/`clac` with SMAP, PAN on AArch64
  -- was a no-op on both CI CPU models, so an unbracketed access passed
  every boot: booting the unchanged image on `cortex-a76` failed 5 of
  265 (four ASID tests reading user pages outside the bracket, and the
  `el2` test because the stage-2 walk started at a level the
  architecture forbids below 43 bits of physical address, the boot
  self-check disabled the backend, and the disabled backend kept EL2's
  vectors). Now `make test-guard` boots the same image on a
  protection-capable model per architecture and the harness requires
  the kernel's own `hardening:` line whole, the `uaccess-guard`
  self-test's "guard live" and, on x86-64, `usertest: umip: enforced`;
  the default boot stays the control and carries the `WARN` naming what
  is absent. The three faults are fixed: the bracket in the ASID tests;
  a pure, host-tested `hv_s2_layout` rule (level 0 above 42 bits, level
  1 from concatenated root pages at or below; the SMMU driver refuses
  what the IOMMU walker cannot build); and `arch_hv_disable`, which
  needed a call of the switch's own (`HV_EL2_CALL_HANDBACK`), since the
  stub's calls are gone once the switch owns EL2 -- proved by
  `hv-disabled` with an injected self-check failure. The native ABI's
  `mmap`, `mount`, `umount` and `open` refuse an unknown flag bit with
  `-EINVAL`. `SCTLR_EL1.WXN` is set on every AArch64 CPU from the
  kernel's own tables on, and `make test-wxn` executes a deliberate W+X
  page and requires that panic. 267 self-tests on both architectures on
  both CPU models, the `hv` suite included on `cortex-a76`; the guard
  instructions cost nothing measurable under TCG (PR #140).

- **A name that points somewhere else**
  (`docs/audit/next-subsystem-symlink.md`). The VFS had three vnode
  types and no way to offer a fourth: no `symlink` or `readlink` in
  `vnode_ops`, no call that would reach them, and no type for `stat` to
  report. The Linux personality was worse than absent -- `lstat` was
  aliased to `stat` and `newfstatat` read `AT_SYMLINK_NOFOLLOW` and
  dropped it, so a program that asks specifically not to follow a link
  was told about the target. Now a link is a node: the walk expands one
  the moment it meets it, with a budget of eight and the component count
  that already bounded it, carrying two path buffers from a single
  allocation that a walk without links never takes. A relative target
  resolves against the directory the link lives in; an absolute one
  restarts at the calling process's root, so a link cannot name its way
  out of a root the way a leading slash cannot -- proved by a child
  rooted at a jail writing through an absolute-target link and landing
  inside its own root. `open` is a loop, so `O_CREAT` creates the target
  of a dangling link and `O_NOFOLLOW` refuses a link named last while
  saying nothing about the ones in between. ramfs keeps the target in
  the node and cosmofs in the file's own block, written inside the
  transaction that publishes the entry and given back whole on any
  failure before it; format version 8 gates creation, because an older
  kernel would read a link as a regular file whose contents are a path.
  Three native calls (`SYS_COUNT` 89 → 92), six Linux entry points, and
  `ls` showing a link with its target. 273 self-tests on both architectures (PR #142).

- **The blocks nobody can reach**
  (`docs/audit/next-subsystem-fsck.md`). cosmofs could tell you every
  block was still what it wrote, and nothing could tell you the blocks
  added up. `cosmofs_check` walks the live tree, every snapshot, both
  allocation maps and the inode map under the mount's lock and compares
  what it reached with what the filesystem believes: ten finding
  classes, four repaired because each has one right answer, the rest
  reported because setting the bit of a block that is reachable and free
  may hand out a block in use, and choosing which of two inodes keeps a
  shared block is data loss. A snapshot shares blocks with the live tree
  on purpose, so the union map and the live-generation map are separate
  and only the second can report a cross-link. Pointed at the crash
  suite's replayed images, it found that **every crash strands space**,
  not only the unlinked-but-open file the report predicted: a block
  freed in a transaction keeps its bit until the commit after the one
  that made the new root durable, which is correct for crash safety and
  costs the previous generation's copy-on-write casualties. Measured
  across 199 replayed prefixes: 162 leaked, worst 18 blocks, 1912 in
  all, each reclaimed and clean afterwards. Repair is an argument from
  absence, so it runs only on a walk that is sure of itself: one
  unreadable directory block reports every file named inside it as an
  orphan whose blocks are leaked, and repairing that image would destroy
  them. 281 self-tests on both architectures; seventeen bug-proofs, two
  of which exposed tests that could not fail (PR #144).

- **The pass nobody can run**
  (`docs/audit/next-subsystem-fsctl.md`). cosmofs had two maintenance
  passes -- the scrub, which repairs a rotted mirror, and the structural
  check built the week before -- and every caller of either was a
  self-test. The check was compiled only into debug builds because
  nothing in a release kernel could have called it; the scrub had no
  such gate and shipped as dead code. Three things were missing, and
  none of them was the pass. A mount had no name: it carries no
  identifier, and a path is not one, because the same mount sits at
  different paths in different namespaces and a path names different
  mounts over time. Nothing pinned a mount: unmount infers busyness from
  the vnode hash, which a walk holding a reference does not appear in.
  And there was no channel. So: an id handed out in order and never
  reused; an unmount that **drains** a running pass rather than refusing
  or tearing down under it, terminating because the flag it sets first
  stops a new pass starting; and `/dev/fsctl` (0600), a versioned
  fixed-layout command whose result belongs to the open file that asked,
  with the listing scoped to the caller's mount namespace and the root
  filesystem emitted by name because it deliberately holds no namespace
  reference. Two optional entries on `struct fs_type` let the VFS learn
  that a filesystem has a pass without learning what one is. `fsctl(8)`
  lists, checks, scrubs and repairs; a check that *finds* something
  still exits zero, because a script cannot otherwise tell a broken
  filesystem from a question it could not ask. The first boot panicked
  on a lock-order inversion -- a device operation runs under the vnode
  lock, and the mount table is taken the other way round -- which is now
  a separate lock class and an inventory row. And the first real
  filesystem the tool was pointed at was not clean: **28 leaked blocks
  on the boot's own scratch disk**, because a clean unmount strands what
  its last transaction freed, exactly as a crash does, which nobody had
  measured because nothing could look. 286 self-tests on both
  architectures, debug and release; twelve bug-proofs, one of which
  passed and became an inventory row (PR #146).

- **The commit after the last one**
  (`docs/audit/next-subsystem-unmount-leak.md`). Two units in a row found
  this and neither fixed it. A cosmofs commit publishes its new root and
  *then* clears the freed blocks' bits in memory, marking those bitmap
  chunks for the next commit -- which is correct, because a block the old
  root still names cannot be freed before the new one lands, and which at
  an unmount means there is no next commit. So every unmount, on every
  filesystem, lost the space its last transaction freed: the fsck unit
  measured 1912 blocks across 199 replayed crash prefixes, and the fsctl
  unit found the sharper half when the first real filesystem an operator
  could point a tool at turned out to have 28 stranded blocks after a
  *clean* unmount -- and 41 more when that unit's test stranded some
  deliberately rather than depending on the residue it found. The obvious fix does not converge -- writing the
  bitmap frees the bitmap, so a second commit leaves a third's worth of
  work -- so format version 9 gives the superblock a `free_root` naming
  a chain of blocks that records what this root freed, written before
  the root and made true by it, and replayed by the next mount before
  the bitmap is trusted for allocation. The ordering is the design and
  both halves are load-bearing: everything that allocates must happen
  before the bitmap fixpoint, or the root publishes a bitmap that does
  not know about the record's own blocks and the allocator eats them;
  and the set to record is not final until the fixpoint has run, because
  it frees every chunk it copies. Reserve before, fill after. Two of the
  plan's claims were wrong and the build says so in the report: moving
  the snapshot filter ahead of the fixpoint corrupts a snapshot's member
  table, so the filter stayed and the *question* was extracted instead;
  and "a superseded record is freed outside the filter" was not true of
  the code, because a deferred free goes on the list phase 7 filters --
  found by writing the test that argument never had. Four tests passed
  their own bug-proof and were rebuilt before they measured anything,
  one of them three times. Review then found three failure paths where
  the happy path was right and the unhappy one was not: a commit that
  failed after reserving the record's blocks kept them, an over-reserved
  block had nowhere to be recorded when the last chain block came out
  exactly full, and a record whose count was past what a block holds was
  read as empty. The third corrected the report as written -- refusing a
  root is not refusing the filesystem, because cosmofs keeps two and
  falls back a generation to a whole one. The crash suite's
  stranded-block total is now zero and its weakened assertion is gone.
  297 self-tests on both architectures, debug and release (PR #148).

- **The list the root does not name**
  (`docs/audit/next-subsystem-snap-deadlist.md`). The record of what a
  transaction freed fixed the frees and not the holds. A block a
  snapshot still occupies was appended to that snapshot's deadlist from
  the commit's release loop -- *after* the root was published -- by a
  call that allocated a block the published bitmap did not know about
  and dirtied two blocks for a commit that an unmount never makes. The
  snapshot list was also the one metadata chain in the filesystem
  rewritten **where it lay**, so a crash between that write and the next
  root left the surviving root naming a list belonging to a transaction
  that never happened. The inventory row called for the free record's
  reserve-before-fill treatment; that alone would have traded a leak for
  a corruption, because an append moved in front of the root under an
  in-place update is an append the *old* root can see. So the snapshot
  list and its deadlists are now copy-on-write, published by the same
  superblock write as everything else -- `snap_root` names the list and
  nothing else does -- with the blocks taken from the commit's existing
  reservation, the superseded ones freed exempt on the rule the free
  record established, and the verdict "does a snapshot hold this" taken
  once per freed block instead of once for the record and again for the
  release loop, which now clears bitmap bits and nothing else. **The
  report's own analysis was wrong in one place and the crash suite said
  so on its first run**: the release loop's append *was* a crash hazard,
  not through its entries but through the pointer it wrote into the
  in-place list -- a deadlist head neither written nor allocated under
  the surviving root, `unreadable` and reachable-and-free at once, at
  prefix 125, block 23. A control with the change disabled failed
  identically, which is what said the defect pre-dated the unit. Nothing
  had ever tested it, because **the crash suite had never taken a
  snapshot**; it does now, and asks per prefix a question the structural
  checker cannot -- a deadlist's entries are claimed non-live, so one
  block on two lists is not a duplicate claim and not a finding. 334
  prefix images, 0 blocks stranded, 1312 deadlist entries examined, none
  duplicated. The previous unit's weakened bound, `alloc_not_seen <= 4`,
  is `== 0`. No format change: the on-disk shapes are unchanged and only
  where their blocks live differs, so `CFS_VERSION` stays 9. One of the
  new tests passed its own bug-proof and was rebuilt: comparing
  `snap_root` across two commits compares equal on a filesystem that
  copies perfectly, because the allocator hands the superseded block
  straight back, so the measurement is taken across one commit instead.
  (PR #150).

- **The name is gone and the handle is not**
  (`docs/audit/next-subsystem-orphan.md`). The last clause of a row two
  units in a row named and neither took. `cfs_unlink_common` removes a
  name and zeroes the link count; the blocks are released later by
  `cfs_evict`, when the VFS drops the last reference -- and a commit can
  land between the two, leaving a durable filesystem with an inode whose
  extents are intact and which no directory entry reaches. A crash or a
  forced unmount after that lost the inode and its blocks for good,
  because no mount reconsidered them: `cosmofs_check` found them and an
  operator with the repair flag got them back, which is the workaround
  with a person in it that the free-record unit had already refused. The
  tree carried a test whose comment called this "the leak the design
  admits by omission" and whose assertions described it. Format version
  10 gives the superblock an `orphan_root` naming a chain of inodes the
  root still owes, written before the root and replayed at the next
  mount by doing what `cfs_evict` would have done -- which means queuing
  the blocks and clearing the slot, so the space comes back when that
  mount's first commit publishes it, as an ordinary eviction's does. **It is a record, not a
  list**, and that is the design: the set is derived, so each commit
  writes it whole and nothing is edited on disk -- unlike the snapshot
  list, nothing here is copy-on-write -- and an ordinary unlink's add
  and eviction cancel in memory, so a filesystem holding nothing open
  across a commit writes no record at all. Review corrected the plan
  twice: **directories reach this state too**, because a working
  directory is a referenced vnode and an empty one can be removed under
  it, and the replay must not touch the parent's link count, which
  `rmdir` already decremented; and the cancel is not a guarantee,
  because the filesystem lock is dropped before the VFS drops the last
  reference. The build corrected it twice more: `cfs_inode_read` calls
  an inode with no links absent, so the first replay reclaimed nothing
  until it used the raw read the structural check already had; and the
  reclaim lands on the mount's first commit rather than on the mount,
  because the root still names those blocks -- and a replay that fails
  after queuing them must fail the mount *and* clear the queue, or the
  older-root fallback commits frees that root's inodes still name. Two test oracles measured
  the wrong thing before they measured anything -- one compared against
  a filesystem that had no record either, and the next asserted sixteen
  blocks for a 64 KiB file that compresses to five. The crash suite now
  holds a handle across a sync: 410 prefix images, 0 stranded, and with
  the replay disabled it fails at prefix 213 reporting one orphan, which
  is what says the workload is not vacuous. 312 self-tests on both
  architectures, debug and release (PR #152).

- **Four windows nothing has ever raced**
  (`docs/audit/next-subsystem-lifetime-windows.md`). The first unit in
  six that is not cosmofs. The lifetime and quiescence report states its
  ordering argument as a table of claims and then says how each was
  checked -- a host model under sanitizers, plus review -- and lists as a
  risk that ordering is "verified by review and sanitizers, not by a
  model checker". That is good evidence for the algorithm and none at
  all for the four places where the algorithm meets a driver, a socket
  or a device, because nothing had ever run the other side:
  `straggler_ipis` was incremented in one place and read in none;
  `blk_unregister` was called by two tests and in both the device was
  quiescent; `timer_cancel_sync` was tested on a probe, which is
  evidence for the primitive and not for four uses of it; `vpci_remove`
  ran only on module unload. Seven tests race them now, each holding its
  window open with a hook rather than a stopwatch. **Three of the four
  windows are closed and the fourth is narrowed**: removal is asserted
  to be the whole unbind -- the driver's hook *and* the model's
  bookkeeping, since the hook alone leaves a bound device holding a
  dangling `drvdata` -- but on a device of the test's own, because the
  machine's live virtio-blk is the scratch disk the filesystem tests run
  on and a boot-time suite that removes it destroys the run. Driving
  `vpci_remove` itself with real I/O outstanding needs a virtio device
  dedicated to removal in the test machine, and stays an inventory row.
  The numbers, from one run: 6 kicks from that waiter over a 32 ms
  wait with the spinner unhelped, 5749 units of work on a third CPU while
  one stalled the waiter, 15 accepted and 349784 refused across the
  unregister window, an unregister that spun 6118 times for a submitter
  parked inside the driver, a cancel that spun 96 times for a callback
  holding a pcb it had not yet taken a reference on. **The review was
  worth more than the run.** It caught three oracles that measured the
  wrong thing: a kick credited with a completion it could not have
  caused, a drain window no submitter ever occupied, and a hold placed
  after the callback takes its reference -- which would have measured
  reference counting and passed with `timer_cancel_sync` stubbed out --
  plus a removal hook that would have left a bound device with a
  dangling `drvdata`. **And the unit's own findings came before it
  ran**: a CPU publishes at interrupt return only when `preempt_count`
  is zero, so the straggler kick cannot help the spinner its comment
  named, and what it is worth for the population it *can* help is
  unproven because arranging that is a phase coincidence. The comment is
  fixed and the question is filed. No use-after-free, no bio reaching a
  detached driver, no hung unregister -- which the report said in
  advance it would report as such and keep the tests. Also corrected:
  the inventory row claiming nothing here could attempt an unprivileged
  open was stale, and what was left of it was two doors added after that
  suite. 319 self-tests on both architectures, debug and release
  (PR #154).

- **Two timestamps and no rule about subtracting them**
  (`docs/audit/next-subsystem-cpu-clock.md`). `clock_now_ns()` is a
  per-CPU clock on x86-64 that the whole tree treated as a machine-wide
  one, and `has_invariant_tsc` -- the one fact that says whether the
  counter is even usable that way -- had been detected at boot since this
  kernel had an x86 port and read by nothing. **The sweep was the unit.**
  Planned as step 6, a re-check of step 1, it was run first as a grep
  rather than a re-reading and changed the plan twice. The report called
  `sched_dump` "the one place with a hand-rolled guard"; there were
  three, written independently, each for the same reason and none
  referring to the others. And rewriting the block-timeout scan as
  `clock_since_ns(stamp)` re-reads the clock per bio *inside a spinlock*,
  against a `now` that moves underneath the comparison -- a regression
  step 1 had already written before the grep caught it -- so
  `clock_delta_ns(now, stamp)` is the primitive and `clock_since_ns` its
  fresh-read form. The classification rule is not the one the report
  implied either: a thread that sleeps between two clock reads wakes on a
  different CPU, so a plain `t0` in a local variable is a foreign stamp,
  and that is nearly every timing assertion in the suite (**that premise
  was itself wrong, and the thread-migration unit below says so: this
  kernel pins a thread to one CPU for life, so those stamps were
  same-CPU when they were swept; **and true again since the
  percpu-migration unit below, which is when threads began to move**) -- 42 such
  sites, 20 shared-state ones, 4 in userland the report had not noticed,
  1 deliberately left plain (the tick cost, where saturating would hide a
  counter going backwards on one CPU) and 4 that are not elapsed times at
  all; 66 changed in all. **Then the gate fired on the first machine it met.** QEMU's
  x86-64 TCG does not advertise an invariant TSC and refuses to be asked
  to (`-cpu ...,+invtsc`: "TCG doesn't support requested feature"), so
  the only x86-64 machine this project runs on is one where the kernel
  must decline to promise -- while its counters demonstrably agree, 0 ns
  outside the bracket over 2400 handshakes. It declines anyway, because
  the promise is about the hardware's contract and not about what happens
  to work today. The report's fallback for that case does not exist: PIT
  channel 2 is a one-shot calibration gate, not a free-running counter,
  and there is no HPET driver. So the kernel keeps the TSC, still
  monotonic per CPU, and gives up the cross-CPU claim instead. **The
  measurement runs anyway** -- gating it on the bit would have made it
  dead code on every machine here -- and reports what it found without
  acting on it. Its first run reported an uncertainty of ±0 ns, which is
  a promise no measurement can make: the narrowest bracket had width
  zero, the counter not having advanced across a handshake that certainly
  took real time. The bound is floored at one counter tick now, and a
  test keeps three cases apart permanently: 0 only when nothing was
  measured, unbounded only when the kernel has declined, otherwise at
  least one tick. **And the unit found a live dependency on the property
  it was defining**: `blk-unregister-drain` asserted an order between two
  events on two different CPUs by comparing their timestamps, which is
  exactly what the kernel had just stopped promising -- it uses an atomic
  sequence number now and depends on no clock at all. Ten new tests;
  the two cross-CPU oracles pass trivially on every machine here, so the
  injection that would fail them runs in CI rather than in a terminal.
  Review then spent five rounds on one finding the report had scoped out
  -- that a *deadline* is a timestamp too, so one built on one CPU and
  tested on another is unsound where the offset is unbounded -- and was
  right to keep asking. It is fixed: a machine-wide tick advanced by a
  designated CPU, with ownership taken over by another when its owner
  stops ticking, so the counter cannot stop while any CPU still ticks.
  Two earlier shapes were built and reverted first, and the test that
  ships with the third creates exactly the failure that killed the
  first. What does not run anywhere available: the applied correction,
  since no machine here both has a per-CPU counter and advertises it as
  invariant.
  329 self-tests on both architectures, debug and release (PR #156).

- **A thread that could never move, on a CPU chosen once**
  (`docs/audit/next-subsystem-thread-migration.md`). Half of this unit
  shipped and the half it is named for did not, which is the result
  rather than an excuse. `pick_cpu` compared with a strict `<`, so ties
  went to the lowest-numbered CPU — and because `nr_running` counts only
  what is runnable *now*, and a kernel thread is blocked almost all of
  its life, the queues had usually drained to zero between creations and
  every CPU tied. **So every thread created on an idle machine went to
  CPU 0, and nothing ever moved it.** Measured: 8 of 14 threads and 94%
  of context switches there. Ties rotate now, which fixes the placement
  half; the test had to be built around a surprise, since threads created
  back-to-back already spread (each raises its target's count) and only
  threads that *block* pile up. **The balancer was built, worked, and was
  removed.** It moved threads correctly — CPU 0 to 6 of 14, CPU 2 doing
  ten times the switches — and made three of four aarch64 boots fail,
  once with seven concurrency tests at once, against four of four passing
  without it. Seven together is corruption, not timing, and it was not
  found; what was ruled out is written down so the next attempt starts
  past it. Removed rather than left behind a flag, because a balancer
  switched on only by its own test closes nothing and reintroduces the
  instability wherever it is switched on. **The failure was worth more
  than the feature.** lockdep cannot check a two-run-queue lock order,
  because both are one class and the nesting annotation only says
  "deliberate" — an invariant claimed otherwise and is corrected.
  `rq->current` *can* be in a ready list, which the report and two
  comments called structurally impossible, caught by an assertion kept
  only because the property lived in another file. And the tree holds
  per-CPU assumptions nothing declares: `el2` asserts the hypervisor
  backend owns EL2 "on this CPU" from an unpinned thread, and was correct
  only while threads could not move. 330 self-tests on both
  architectures, debug and release (PR #158).

- **A writeback thread inside a mount that was still replaying.** Not a
  unit: the deferred-work inventory's one open defect, chased on
  request. `cosmofs-orphan-reserved` failed on three of three CI runs
  and none of three local ones, on a documentation-only branch, always
  as one metadata block that would not verify, at a different address
  each time. What opened it was the other architecture: the same test
  panicked x86\_64 with a kernel write at zero in `list_remove` <-
  `cfs_buf_get` <- `freelog_release_previous` <- `cosmofs_sync`, running
  on `cfs-wb`. cosmofs starts its writeback thread lazily, on the first
  dirty buffer, so that a read-only mount has none to join -- and a
  mount's own replay dirties buffers, so the thread was being started
  from inside the replay. It then takes only `mount.sync_lock`, which
  the mount path does not hold, finds `mnt->unmounted` false, and
  commits a half-built filesystem across an `fs->bufs` that the mount
  walks with `fs->lock` unheld, because until `cosmofs_mount` returns
  nothing else is supposed to be in the filesystem. Two threads on one
  intrusive list: an unverifiable metadata block on one architecture, a
  null dereference on the other. The same window let a *failed* mount
  reach `cfs_destroy`, which frees every buffer and the filesystem, with
  that thread still running. The rule is now that no autonomous
  committer exists before the mount is live: the spawn is gated on
  `mount_done` and `cosmofs_mount` starts the thread at the end if the
  replay left anything dirty, and `cfs_destroy` stops and joins for
  itself rather than trusting its caller. Whether that thread wins the
  race is timing and whether it exists during the replay is not, so
  `cosmofs-mount-no-early-writeback` claims the second: it counts the
  replay's dirty marks, which must not be zero or the test is asking
  nothing, and how many of those found a thread already running, which
  must be zero -- that count is the rule. With the gate reverted it
  fails on exactly that count, while `cosmofs-orphan-reserved` still
  passes here -- which is what the three local runs had been saying all
  along. 331 self-tests on both
  architectures, debug and release (PR #160).

- **An invariant written down thirteen times, checked once, and false in
  half the tree** (`docs/audit/next-subsystem-vcpu-regs-size.md`).
  `struct cosmo_vcpu_regs` is the VMState, and its size was stated in
  thirteen lines across eight files, all of which said 448 bytes. It is
  448 on x86-64 and **496 on AArch64**, and has been since the EL2
  backend landed. The one check lived in a host test that compiles
  whichever block the *build host* matches, so on the x86-64 CI runner
  it passed and could not fail: the invariant's own check never
  compiled the block that violated it. The first plan was to resize both
  blocks to a shared 512. Review asked what protects a caller built from
  the older header, and the answer was nothing -- `SYS_vcpu_regs` takes
  no size and no version and copies `sizeof` both ways -- which led three
  lines above the struct, to the header's own preamble: *"This is user
  ABI: numbers and structures here are stable."* x86-64's 448 is correct
  and stable; the AArch64 ABI is 496. **The documentation was what was
  wrong**, so the unit resizes nothing: it asserts each real size with
  `_Static_assert` in the UAPI header, where the check runs in every
  translation unit on every architecture instead of in one host binary,
  and corrects the twelve lines that were wrong. The cross-architecture
  equality rule is gone and bought nothing -- every caller and copy uses
  `sizeof`. Deleting the stale host assertion had a second effect worth
  more than the first: `test_hv` is ninth of twenty-three in
  `HOST_TESTS` and the target stopped there, so **fourteen host suites
  had never run on an arm64 machine**; they run now, and all pass.
  `hv-vcpu-regs-roundtrip` is new, because nothing had ever checked that
  a register file survives a set and a get: it asserts every field back,
  and asserts the four the backends normalise against their documented
  rules, so removing the `rflags` masking fails the test that documents
  it. 332 self-tests on both architectures, debug and release (PR #162).

- **A filesystem lock held across a device that sleeps**
  (`docs/audit/next-subsystem-chrdev-vnode-lock.md`). `file_pread` and
  `file_pwrite` took the vnode's mutex and dispatched to the character
  device inside it. The inventory row called that a lock-order problem
  and it was one; the larger half is that one of those devices sleeps.
  `tty_read` waits for a line with no timeout, and `ramfs_lookup` hands
  out **one vnode per device node**, so a process blocked at a terminal
  held the lock every other opener of that terminal needs — not slower,
  stopped, until somebody typed. Nothing had ever failed, and the reason
  is worth stating: kernel messages never touch the VFS, the shell
  harness has one reader whose background jobs print nothing while it
  waits, and no other character device sleeps. The one that does is the
  one nothing writes to concurrently, which stops being true the moment
  there is a second session. The `VNODE_CHR` arm now runs with **no
  filesystem lock** — it guards nothing there, and a device's other
  entry points already ran outside it (`ops->open` from `file_run_open`,
  `ops->release` from `file_release`), so this is read and write being
  brought into line with open and release rather than a new rule. It is
  **checked rather than stated**: `lockdep_assert_not_held` sits at both
  dispatches and fires for every character device in every debug build,
  including ones not written yet — a macro that was defined in the tree
  and called from nowhere, which is most of why the row survived. The
  `vnode-chr` lockdep class split, added after `/dev/fsctl` panicked on
  its first boot, is **removed rather than layered over**: it was sound
  and answered the wrong question, since what made a mount-table lookup
  an ordering at all was the lock being held across the device. Three
  proofs: the new `vfs-chr-write-during-blocked-read` fails at
  `writer_returned` in 511 ms before and passes in 17 ms after;
  reverting the fix with the split gone reproduces the original
  `mounts -> vnode` panic, which is what says the two were coupled; and
  with both in place lockdep reports only the six its own suite asks
  for. The test releases its blocked reader on every path before
  asserting, because a test that proves a deadlock by deadlocking is a
  hung boot. New invariant V32. 333 self-tests on both architectures,
  debug and release (PR #164).

- **A count published after the thing it counts.** Not a unit: an
  inventory row this session's VMState work turned up, fixed on request.
  `cfs_writeback_thread` incremented `fs->wb_commits` after
  `cosmofs_sync` returned — after that function had dropped `fs->lock` —
  while `cosmofs_stats` reads the counter and `sb.generation` together
  under it. For the few instructions in between, a reader saw a
  filesystem that never existed: the new generation with the old count,
  which is exactly the pair `cosmofs-writeback` asserts. It failed once
  on aarch64 CI and looked like the two genuine flakes beside it; the
  log is what separated them, because it failed after **80 ms** rather
  than at its 2-second deadline with `committed generation 2` printed
  above it, so the commit had happened and host load explains nothing.
  The count is now taken inside the same hold of `fs->lock` that
  publishes the generation, and the field has exactly two accesses in
  the tree with both under that lock. The race is not deterministic and
  the proof is: `lockdep_assert_held` at the increment means publishing
  it outside the lock panics on the first writeback commit of the boot
  rather than on the one run in a hundred that catches it. 333
  self-tests on both architectures, debug and release (PR #165).

- **A harness that could not say why its own exchange failed**
  (`docs/audit/next-subsystem-nettest-deadline.md`). `net-harness`
  failed seven times in a fortnight, on both architectures, on CI and
  locally, including on branches that add a single Markdown file — and
  two documents had concluded it was host-dependent and unbounded. It is
  neither, but **this unit does not claim to have found the cause, and
  an earlier draft of its report did**. The obvious candidate was a real
  defect: the harness armed a 120-second `accept()` deadline in
  `NetTest.__init__`, which runs *before QEMU is launched*, and closed
  the listener when it expired — so a guest connecting later had its
  connection completed by QEMU's user networking and answered by
  nothing, which is exactly the `ksock_connect` returning 0 with no echo
  that every sighting recorded. Measured, the back-connection lands at
  **72 %** of the boot, which projects onto CI's 140–146 second boots at
  101–105 seconds against a 120-second deadline: a margin of fifteen to
  nineteen seconds. Thin, and not shown to be crossed — across sixteen
  aarch64 jobs a 145.6-second boot passed and a 145.8-second one failed,
  so boot length does not predict the outcome. What the unit *did* find
  is why nobody could tell: **the harness recorded none of those
  numbers.** Every sighting produced `TimeoutError('timed out')` and
  nothing about when the guest connected, how much budget remained, or
  whether the port was open. So the deadline is fixed — bound early,
  accepted after the guest reports ready, one budget derived from the
  run's `--timeout` — and every run now prints its timings whether it
  passes or fails. `tests/boot/test_nettest_deadline.py` (in `make
  host-test`) holds four properties in under a second, including that an
  expired deadline leaves nothing listening, which is why expiry was
  fatal rather than late; restoring the deadline to the constructor
  fails it by name with `got 120.0`. **The inventory row stays open**:
  it is struck when a sighting with the new timings shows the deadline
  was the cause and the fix ended it, and not before (PR #167).

- **Twelve bytes that never arrive** (`docs/audit/next-subsystem-twelve-bytes.md`).
  The guest half of the instrumentation the previous unit added to the
  host. `net-harness` prints `client failed (%d)` with the **connect's**
  result, so every one of its failures has reported that the step which
  worked, worked — the same defect PR #167 removed from the other side
  of the same wire. It now says what `ksock_sendto` and `ksock_recvfrom`
  returned, and asks the connection rather than the global counters:
  `tcp_send_space` before the send, after it and after the read, because
  data sits in the send buffer until it is **acknowledged**, and that is
  per-connection where `tcp_get_stats` counts this connect's own SYN and
  every other socket's traffic. Four outcomes, and they are exclusive:
  never queued; queued and never acknowledged with retransmissions
  climbing; queued and never acknowledged with retransmissions **flat**,
  which would be a defect here whatever else is true; or the send buffer
  **drains** — the data was acknowledged and the host still saw nothing,
  which is what QEMU's user-mode networking being a *proxy rather than a
  wire* makes possible, since it acknowledges into its own buffer before
  writing onward. **This unit is step 1 and stops there.** Twenty-one
  local boots produced one failure — the rate is one in twenty-one, not
  the one in three an earlier draft claimed from a single observation,
  and six boots under CPU load did not raise it. So the instrument ships
  and the next failure reports itself, as #167's did within the hour —
  **and it did, on two of this unit's own CI jobs, one per
  architecture**: `sent -104`, which is `ECONNRESET`, with the send
  buffer untouched across all three samples, `segs_out +0` and the pcb
  `TCP_CLOSED`. So `ksock_sendto` failed and the twelve bytes were never
  written: the connection had already been reset, while the host had
  accepted it a second earlier. Every framing of this defect so far,
  this unit's own title included, describes a symptom of something that
  had already happened, and the question is now what resets an
  established connection between `ksock_connect` returning and the next
  statement. The aarch64 job narrows it one step further with
  `rsts_in +1` — an inbound RST accepted in sequence, so the reset came
  off the wire rather than from this stack — while the x86-64 job's
  `+0` for the same failure is the instrument's window starting after
  the connect, not a run without a reset. Who sent it is still not
  named, because `tcp_get_stats` is machine-wide and the pcb's own
  pending error is never read; that is the next unit's first step. The
  inventory row stays open, narrowed. 333
  self-tests on both architectures, debug and release (PR #169).

- **A socket can be asked what went wrong.** The stack has always known:
  `pcb->error` is set at six sites with four errnos — reset, refused,
  timed out, refused by the firewall — and `struct socket` carries a
  second field, commented *"pending asynchronous error"*, that **nothing
  ever wrote**. `sock_set_error` had zero callers while five sites tested
  the field, and behind that dead setter sat a real bug: `ksock_accept`
  read `return take_error(s) ? take_error(s) : -EINVAL`, and `take_error`
  clears as it reads, so the second call answered 0 — `accept` returning
  **success** with its out-parameter unassigned, live the moment anyone
  called the setter. Meanwhile `icmp_input` consumed only
  fragmentation-needed and echo, so this host **sent** ICMP
  port-unreachables and had never **received** one, and a connected UDP
  socket talking to a closed port waited forever. And no caller could ask
  for a verdict at all: `SYS_ioready` says *that* a socket is broken and
  never which way, the native ABI had no socket-option call, and the
  Linux door refused every `getsockopt` while `setsockopt` returned **0
  for every `SOL_SOCKET` option and did nothing** — so a program setting
  `SO_RCVTIMEO` was told it worked and then blocked forever. This unit
  makes the verdict a thing you can ask for: `ksock_error` reads it once
  (clearing by compare-exchange, so two readers cannot both be told the
  same error) and takes **no lock**, because three of its five callers hold `s->lock`
  and two do not and the writer runs in packet-receive context where a
  mutex cannot be taken — which is a rule the field never had and the
  reason the first draft of the design would have recursed on a
  non-recursive mutex. `udp_error_notify` gives the field its first
  writer, from an `icmp_input` branch that reuses the quoted-header parse
  `icmp_needfrag` already had and delivers only to a **connected** socket
  whose whole four-tuple the message quotes (RFC 5927: the bar N16 sets
  for a reset). `SYS_getsockopt` (92) carries `SO_ERROR` — one option,
  positive errno, cleared by the read — with the Linux door forwarding to
  the same kernel path rather than growing its own, and `setsockopt`
  refusing what it does not implement. Invariant N21. Five bug-proofs,
  each shown to fail for its stated reason: the double call makes
  `accept` return the wrong thing, cutting the delivery makes the UDP
  socket wait, dropping connected-only lets an unconnected socket take
  another flow's error, giving the accessor the mutex stops the kernel,
  and a delivery that commits by errno alone destroys a second verdict of
  the same value that nobody had been told — which is why the pending
  error is one 64-bit word carrying a generation as well as an errno, and
  why a syscall peeks, copies, and only then commits the clear rather
  than taking the verdict and putting it back. `net-harness` now prints the pending error and samples its
  counters *before* the connect, which is what PR #169's window was too
  late for. 337 self-tests on both architectures, debug and release
  (PR #171).

- **A hardware error the CPU corrected no longer kills the machine.** An
  SError on AArch64 and a machine check on x86-64 are the same class — a
  fault the CPU could not attribute synchronously — and both ended in
  `panic`. Every SError reached `aarch64_trap_entry`'s `default` arm,
  which **relabelled the frame `ARCH_TRAP_GENERAL_PROTECTION`**, so a
  machine stopped by an asynchronous abort reported a general protection
  fault; and vector 18 had no handler at all, so a machine check panicked
  through `arch_trap_unhandled`. Both now classify: `arch_async_error_class`
  answers *corrected* only for a syndrome that positively says so — on
  AArch64 `ID_AA64PFR0_EL1.RAS` non-zero with `ESR_EL1.IDS` clear and
  `AET = CE`; on x86-64 **at least one valid bank**, every valid bank
  `UC == 0`, no `PCC` or `OVER`, and `RIPV`, across all `MCG_CAP.Count`
  banks. That first x86 clause is not redundant: without it "every valid
  bank is clean" is true of *no banks*, and a machine check carrying no
  record would read as corrected. Everything else panics, naming the
  class and printing the syndrome. **No process is killed** — an
  asynchronous abort's frame names the context interrupted when the error
  was *delivered*, not the one that caused it, so nothing here may choose
  a victim; attribution needs the RAS error records and is a unit of its
  own. Invariant **I-ARCH-16**. Five bug-proofs, each shown to fail for
  its stated reason — the vacuous bank rule, the missing-FEAT_RAS rule,
  the SError vector back in the panic arm (`KERNEL PANIC: exception in an
  unsupported vector slot 7 (EC 0x2f)`, dead in 8.8 s), the unregistered
  machine-check vector, and a bank scan that stopped at 32 and pronounced
  on the prefix — which is the vacuous rule again in a different
  disguise, a check ranging over less than it claims. Two things the building found and
  the report had not: `HCR_EL2.VSE` is inert without `AMO`, since the
  host runs `HCR_EL2 = RW` and nothing else; and **EL1 runs with
  `PSTATE.A` masked for the kernel's entire life** (`daifset #0xF` at
  boot; the only unmask anywhere is `daifclr, #2`, which is IRQ), so the
  kernel never takes an asynchronous abort while running — EL0, entered
  with DAIF clear, is the live path. Whether EL1 should unmask `A` is
  recorded as I-ARCH-16's gap rather than settled here. A real corrected
  SError, injected through `HCR_EL2.VSE`, is taken at EL1 and execution
  continues on the guard boot (`cortex-a76`, which has FEAT_RAS;
  `cortex-a72` does not, and the test says so rather than passing
  quietly). 339 self-tests on both architectures, debug and release
  (PR #173).

- **A grace period ends when the last CPU publishes, not at the next
  sleep boundary.** `synchronize_quiesce` polled — `thread_sleep_ns(TICK_NS
  / 2)` in a loop — so nothing told the waiter that the last CPU had
  published one microsecond after it went to sleep, and a 2 ms request is
  serviced at the next 4 ms tick. It blocks on a queue with a deadline
  now, woken by a CPU passing a quiescent point: **about 3.9 ms a grace
  period against 4.3–7.5 ms**, on four idle CPUs, with the spread
  collapsing as well as the mean. Every synchronous caller gains it —
  `interrupt_unregister`, module unload, `netif_unregister`, the
  receive-hook removal, and the `call_quiesce` batch worker, which is why
  the deferred form never escaped the floor either.
  **The report's premise was half wrong and the unit says so**: a grace
  period is *not* over in microseconds. It is over when the other CPUs
  reach a quiescent point, which while they are halted in
  `arch_cpu_wait_for_interrupt` means their next tick — and that ~3.75 ms
  is untouched. What went is the polling overshoot on top of it.
  Two more of the design's claims died in the building. The wake cannot
  live in `quiesce_note_quiescent`: that runs inside the scheduler, where
  the AP bring-up path publishes holding a run-queue lock with interrupts
  off, and waking from there reaches `schedule_internal`'s assertion —
  the machine dies five seconds into boot. And the two trap returns are
  not enough, because an idle CPU is halted, so the publish that finishes
  a grace period comes from `idle_main`. Three wake sites, all of them
  contexts that hold nothing and call `schedule()` a line or two later.
  The deadline stays, and is the correctness argument rather than a
  hedge: `pending == 0` is still the whole condition, so a missed or
  spurious wake costs one re-check and a defect in the wake path can only
  make the wait longer. Invariant **Q18**, and a new `wait_event_timeout`
  — the tree's first timed wait — with its own three-arm test. The
  assertion is that the wake **fires** — wakes delivered to a queued
  waiter, identically zero unless the path runs — and not that a grace
  period was fast; three earlier versions asserted timing in disguise and
  none of them was sound. Found next door and fixed: a thread
  killed while sleeping cancelled its stack timer with `timer_cancel`,
  which only promises the callback will not *start*. 341 self-tests on
  both architectures, debug and release (PR #175).

- **The harness can say which connection it accepted.** `net-harness`
  failed repeatedly over three weeks, on both architectures, on CI
  and locally, several times on branches that change no code — and said
  only `TimeoutError`. The cause was on the *host* side, where three
  earlier units had not looked: `nettest.py` listened with a backlog of
  one and accepted exactly once, blindly, treating whatever it dequeued
  first as the guest's. It never checked. **The failure was reproduced
  deterministically**: occupying that single backlog slot before QEMU
  starts reproduced the signature on the first boot, and the packet
  capture shows slirp acknowledging the guest's twelve bytes into its
  own buffer, never delivering them, and resetting the guest ten seconds
  later — the guest correct from first SYN to final reset, which is the
  outcome `nettest.c`'s own comment predicted before it was ever
  observed. The rule now: **the guest's connection is the one that
  delivers `cosmo hello\n`, and every other connection is evidence that
  gets reported.** A backlog of eight, a select loop over every
  connection that arrives, a per-connection receive budget measured from
  its own accept, and a failure line carrying a roster — each peer, when
  it was accepted, bytes read, a thirty-two-byte preview — in place of
  "connection accepted at 90.9s", which was a time without an identity.
  A connection that arrives and never delivers the request is still a
  failure, so the deeper backlog cannot turn a real guest fault into a
  pass.
  Two side facts closed by measurement: a backlog of one makes a second
  connect **hang silently** on this host — the SYN dropped, no refusal —
  so a stale connection both won the accept and stalled the real one;
  and `free_port` is clean, zero collisions in three thousand triples.
  A baseline the thread never had: a healthy back-connection is
  SYN-ACKed in **150 µs** and completes in **52 ms**, which is what made
  sighting twenty-two's `connect 0 in 1031 ms` readable at all.
  **And it answered on its own CI, against the hypothesis that built
  it.** Sighting twenty-three landed on this pull request's aarch64 job
  and the roster said `1 connection(s): … 0 byte(s)` — **exactly one
  connection, carrying nothing** — and sightings twenty-four and
  twenty-five said it again, three times running. So the wild trigger is
  *not* a foreign connection: the stale-slot reproduction reproduces the
  symptom without being the cause. The guest's connect succeeds but
  takes 787 ms to 1116 ms against a 150 µs baseline, and a
  SYN-retransmission constant read off the first three sightings was
  **withdrawn** when the fourth answered the first SYN with
  `retransmits +0`. The locus is **slirp's own host-side connect**, and
  the guest's side is fully accounted for. Still unnamed: why that
  connect stalls and then fails. Host-side only: no kernel change, no new API, no
  self-test registry entry. Eight host tests that run in about six
  seconds without booting anything, and the bug-proof is that the
  stale-slot case fails against the old harness with exactly the wild
  symptom — `back_error: timeout('timed out')`, zero of twelve bytes,
  9.9 s (PR #177).

- **The straggler kick is worth something, and now there is a number.**
  After 8 ms of waiting, `synchronize_quiesce` sends an IPI to every CPU
  still pending, up to eight times. Nothing counted a kick that
  *worked*: `straggler_ipis` counts kicks sent, so **no number in the
  tree would have changed if the kick were replaced by a no-op**, and
  the code said as much — "an open question rather than a measured
  fact". A kick that worked is now defined as narrowly as it can be, a
  publish that happened in that kick's **own trap return**, and counted
  there: a kind of its own (`IPI_QUIESCE_KICK`), a per-CPU flag its
  handler sets, and each architecture's interrupt tail reading **and
  clearing it unconditionally** before deciding whether it may publish,
  so the flag cannot outlive the trap that set it and claim a later
  publish. Invariant **Q19**.
  **The answer: it works, but barely — one attributed publish in eight
  boots, about 220 kick IPIs, and that one on AArch64.** The decision
  rule was written down before the measurement, and it says a counter
  that rises means the kick stays; deletion, which the report called the
  likely outcome three times, is off the table — on evidence thin enough
  that the follow-up should widen the sample first. **A first version of
  this said four per cent and was wrong**: it counted publishes by a CPU
  that had *already* published the target epoch, which are correct,
  cheap, and advance nothing. Attribution now requires the publish to
  have **moved** this CPU's epoch, which took the rate from 7-in-161 to
  1-in-220.
  **And the population the kick's own comment named is not the reason.**
  The adversary was built as designed — phase-locking a short read-side
  section over the target CPU's tick — and showed the opposite of what
  it was built to show: that CPU publishes *without* a kick, because
  `schedule()` publishes at entry and the covered tick still sets
  `need_resched`, so the `preempt_enable` ending the section that hid
  the tick publishes a moment later. The publish was never confined to
  the trap return, which is the premise the story rested on.
  **That is a local result and CI does not reproduce it reliably** —
  there the covered CPU has been seen both publishing while its ticks
  were hidden and still pending after a hundred milliseconds, on both
  architectures — so the test now reports the outcome rather than
  asserting it, and whether the variation is the population or a
  non-portable adversary is unsettled (invariant **Q19**). Where the
  the one attributed publish came from is now a question the counter can
  answer and argument could not.
  The other half of the measurement is the half that makes it
  attribution rather than a tally: `quiesce-kick-spinner` takes eight
  kicks inside a read-side section and publishes **none** of them. A
  counter that only goes up is not attribution. 343 self-tests on both
  architectures, debug and release (PR #179).

- **The harness can say what the connection it accepted was doing.** The
  accept unit answered *which* connection arrived; it has answered the
  same way every time since — one connection, carrying nothing — and
  nothing was recorded about that connection itself, because the harness
  closed it in a `finally` without asking. Now every connection carries
  **how it ended**: `closed` (an orderly FIN), `error` **with its
  errno**, `deadline`, or `wrong-data`. Those were all `0 byte(s)`
  before, so no sighting could say whether slirp closed its end or the
  harness merely timed out — the most valuable bit the roster lacked.
  On Linux it carries the connection's TCP state too, separating slirp
  holding an open socket and never forwarding from slirp having closed
  it. On the failure path only, a timed probe through the **same slirp**
  to the guest's echo service asks whether that path was answering at
  all; the reading is asymmetric and the line says so, since a slow
  answer implicates slirp *or* the guest and cannot separate them.
  **Nothing is written to the accepted socket**: a write into
  `CLOSE_WAIT` succeeds, so it cannot tell an open peer from a closed
  one — that was the first design and it could not have discriminated.
  Neither could the second, which flattened a reset into an orderly
  close, in the one case this defect is known to involve. The bug-proof
  is that an open, a closed and a resetting peer must read **three
  different ways**, asserted rather than assumed.
  A host-side packet capture would be the better measurement and needs
  root, so it is left to a human with `sudo` rather than designed into a
  test.
  **It answered on its first outing.** Sighting thirty, on this unit's
  own CI: the guest's half was reset (`sent -104`) while slirp's
  host-side half was **`ESTABLISHED`, open and silent** — ended by the
  harness's deadline, not by a FIN or a reset — and a probe through the
  *same* slirp answered in **1 ms to connect and 1 ms to echo**. So
  slirp tore down one half of this connection and orphaned the other
  while remaining perfectly responsive to everything else. That is a
  **per-connection failure inside slirp**: not a stall, not a foreign
  connection, and not this kernel, whose side has been fully accounted
  for since the socket-verdict unit. It does not name a line of code —
  it names the component and the shape, which thirty sightings had not.
  343 self-tests on both architectures, debug and release (PR #182).

- **An ARP retry can no longer outlive the interface it points at.** ARP
  and ND entries held a **bare** `struct netif *` and took no reference.
  Their ageing passes copy that pointer out from under the table lock,
  release the lock, and then dereference it — `send_arp` reads
  `nif->mac`. Meanwhile `netif_unregister` flushes those tables and drops
  what can be the last reference. **Nothing closed that window**: the
  per-CPU barrier a step earlier is for the receive path, by its own
  comment, and `age_work` re-arms every second — so a retry could begin
  *after* the barrier and read the interface after it was freed. The code
  survived by the timer not having fired.
  Both retry lists now take `netif_get` as they copy and `netif_put`
  after the send, which is sound because the flush takes the same lock:
  an entry present under it means the unregister's flush has not run, so
  the registry's reference is still held. Invariant **N22**, with the
  sweep it came from — `tapsvc` holds one too and is safe by explicit
  ordering, which the invariant now records rather than assumes.
  Entries deliberately do **not** hold one each: the flush already
  clears them, so per-entry references would turn a missing flush from a
  dangling pointer into a leak without fixing the dangling pointer.
  Flushing now also **counts what it drops** — `pending_dropped` for ARP
  and a new `nd_pending_dropped` for ND, which keeps its statistics in a
  different struct, so one fix was invisible to the other.
  The tests park a retry in that one-unlock window and run
  `netif_unregister` to completion against it, rather than racing two
  threads: the driver's release must not have run, and the reference
  count must show the retry's hold. 347 self-tests on both
  architectures, debug and release (PR #184).

- **A module zombie is collected without being asked for.** A module
  whose objects outlive its unload keeps its whole image mapped **and
  its dependencies pinned** — `drop_deps` runs at the free, not the
  unload — so one left behind blocks unloading everything beneath it.
  The only reaper was `module_unload` of the zombie's own name: a
  request nobody had a reason to make, which a replacement loaded under
  that name hid entirely, and which took one call per zombie when a
  name had more than one. **It survived because the happy path was
  tested and passed** — the mechanism worked, and nothing invoked it.
  A sweep now frees every zombie whose objects have gone, by identity
  rather than by name, at the top of a load and on **every** exit from
  an unload — including the `-EBUSY` a pinned dependency returns, which
  is the one action someone takes on discovering the pin. The ordering
  is the point: an explicit `module_unload("name")` is a real request
  and must still find its own zombie, so the named paths run first and
  the sweep never steals it. Invariant **M24**, with
  the two properties such a walk needs — removal-safe iteration, and an
  **acquire** load of `live_objects` so module text is never unmapped
  ahead of the final release.
  A load also reserves its publish slot **before** `init()` runs, so
  exhausting `MODULE_MAX_LIVE` returns `-ENOSPC` instead of panicking
  after the module is already initialised, linked and counted — where
  returning an error would have been worse than the panic.
  352 self-tests on both architectures, debug and release (PR #186).

- **A slow section is named instead of the whole suite.**
  `process-user` was one `SELFTEST` line standing for the entire
  user-mode suite — nine sections, about 540 checks in them and 54 more
  outside any section — so when it was slow nothing said which part
  was, and its budget had to be widened twice blind. On CI it reached
  **8284 ms**, past the 8000 ms every ordinary test is held to,
  surviving only on its own 20 s composite budget.
  `init --selftest` now drives a **table** of sections and times each
  call, printing `USERTEST: section <name> <ms> ms` and a total; the
  harness parses them and names the slowest beside the per-test
  summary. The table rather than ten bracketed calls is the point: the
  driver is the only caller, so a section cannot be added without a
  line — where the suite's existing `usertest: … ok` prose lines were
  a convention two of the nine had already stopped honouring. **No
  per-section budget**, because rationing a section that got more
  thorough is the defect this replaces; the numbers are for
  attribution. The first measurement disagrees with the source: `svc`
  is two fifths of the suite from **34** checks and nine sleeps
  waiting on service state, while `proc` with 235 checks is smaller —
  time here is spawning and waiting, not checking. Invariant **F13**,
  34 host checks in `tests/boot/test_usertest_sections.py`.
  352 self-tests on both architectures, debug and release (PR #188).

- **The checker checks what the format promises.** `cosmofs_check`
  took three of the format's invariants on trust and had five
  reporting paths that nothing had ever made fire — code whose
  behaviour was unknown rather than merely uncovered. Runs are now
  verified to **ascend by `lblk` and not overlap**, checked as they
  stream past with one `prev` per inode and no new memory; ordering is
  tested first and the overlap test skipped for a pair that fails it,
  because every descending pair also begins inside its predecessor and
  the two are different repairs. The end of a run is computed in 64
  bits, so a run near the 2³²-block bound cannot wrap and hide a real
  overlap. A **name repeated in one directory** is reported through a
  fixed 4 KiB bitmap whose hit only means *maybe*: the directory is
  re-scanned to confirm, so a collision costs a re-scan and never a
  wrong finding — and the names pass completes **before** the walk can
  recurse, or a subdirectory clears its parent's sheet. The five
  unfired paths each gained a corruption and a test; all five worked
  first time, against the report's own prediction that one would not.
  Thirteen classes, every one of which a test can now make fire.
  360 self-tests on both architectures, debug and release (PR #189).

- **The two tables threads left behind are locked.** When native
  threads arrived, `malloc.c` and `stdio.c` took locks and `errno`
  became thread-local; `stdlib.c`'s environment and `atexit` list were
  left as they were, and invariant **L8** enumerated three safe tables
  and said "all three are done" while the library had five. `setenv`
  growing the environment calls `free(environ)` while `getenv` may be
  walking it — **a use-after-free in the allocator that same unit
  locked**, reached through a table it was locked to protect — and
  `atexit`'s `g_atexit[g_natexit++]` both lost handlers and could
  write past a static array, because the bound check and the
  increment were separate. One lock now covers both tables, `exit`
  never runs a handler while holding it, and `getenv`'s returned
  pointer stays valid because `setenv` **leaks** the string it
  replaces — deliberate, **unbounded** in the number of overwrites,
  and recorded with its cost so it is not tidied away; a case holds a
  returned pointer across an overwrite and reads it back after the
  heap has been reused at that block's size, so tidying the leak away
  now fails a test rather than nothing.
  Eight cases in `thrtest`, and **the use-after-free is reproduced
  rather than argued**: unlocked, with a thread churning the heap so
  the freed array is reused, the process dies with a `#GP` at the
  same address on three runs of three — a reliable reproduction
  rather than a deterministic one, since nothing forces the
  interleaving. Getting there took two
  corrections — the reader had to look up a name placed *after* the
  padding so it actually walks the array being reallocated, and the
  block had to be reused before the stale pointers in it could be
  wrong. `setenv` frees the array and never a string, so a reader on
  the stale copy otherwise reads correct pointers out of freed
  memory. Unlocked `atexit` separately accepts **33 registrations
  into a table of 32** and loses two handlers. Two fixes outside
  `stdlib.c` came out of building it, both recorded where they live:
  the shell's AND-OR lists were right-associative, so `A && B || C`
  with a failing `A` ran **neither** branch and `/etc/rc.test` could
  never print `SHTEST: FAIL n` (`docs/userland/invariants.md` U11);
  and `cosmo_thread_start` builds a stack by punching a hole in a
  reservation and re-mapping it `MAP_FIXED`, which another thread's
  `mmap` can take in between — `EEXIST` out of a thread start, three
  times on aarch64 CI, now retried while the real repair (a
  `MAP_FIXED` that replaces, as POSIX says) is filed in the
  inventory. 360 self-tests on both
  architectures, debug and release (PR #191).

- **`MAP_FIXED` replaces, as POSIX says, and the range is owned while
  it does.** `space_insert` refused any overlap, so a fixed mapping
  over live memory returned `-EEXIST` and a caller wanting to convert
  part of a range it already owned had to `munmap` a hole and `mmap`
  it back — two syscalls with the range belonging to nobody in
  between, which `vm_user_find_free` will hand to the next
  `mmap(NULL, …)`. `cosmo_thread_start` does exactly that to place a
  guard page below each stack and **lost the race three times on
  aarch64 CI**, getting `EEXIST` out of a thread start; the previous
  unit shipped a bounded retry and filed the real repair.
  `vm_user_map_anon_replace` is that repair: three critical sections,
  because the page-table teardown takes the space lock itself once
  per chunk, with the new region put in under the
  same lock that clears the old ones, marked `VM_REGION_QUIESCED`
  and still claimed across it, so **one region owns the whole
  interval — holes included — at every instant**. An earlier version
  claimed only the regions that existed and left a spanned hole for
  the allocator to hand out, which review caught as a route to a
  kernel panic. The
  claim is an ownership claim — a user fault on such a region
  installs nothing and retries, a kernel fault inside a copy reports
  `-EFAULT`, `munmap` refuses it with `-EBUSY`, and a per-space mutex
  serialises replacements — so the finishing swap cannot fail, which
  matters because every fallible step and the whole page accounting
  happen before the first change. Both doors use it: the native
  `mmap` now conforms, and the Linux personality, which already
  replaced but as an unmap followed by a map (**the same window, one
  door further in**), no longer has it. `COSMO_MAP_FIXED_NOREPLACE`
  keeps the old refusal, because "place this only if the range is
  free" is a real request and the self-tests assert it. libc drops
  the punch, the retry and `STACK_MAP_ATTEMPTS`. Invariant **M40**;
  `vm-replace` and `vm-replace-race`, each bug-proofed by four
  mutations — and one of those mutations found a vacuous case of my
  own, a refusal whose range could not split and so could not show
  that a failure changes nothing. 362 self-tests on both
  architectures (PR #193).

- **`mprotect`, which one personality already had.** The Linux
  personality has been able to change a mapping's protection since
  milestone 10 — `lx_mprotect` over `vm_user_protect`, which the ELF
  loader also uses — and the native ABI could not: this tree's usual
  second-door bug, inverted. `SYS_mprotect` (93) is the native door,
  keeping the native rules `mmap` and `munmap` keep (an undefined
  `prot` bit is `EINVAL` rather than ignored, `len` is a page multiple
  rather than rounded) and translating for the VM layer, which decides
  W^X, holes and claimed ranges. The part that only came out of review
  of the report: **user code cannot make freshly written bytes
  executable on AArch64**, because `dc cvau`/`ic ivau` need
  `SCTLR_EL1.UCI` and this kernel does not set it — so the kernel
  synchronises the instruction stream when a range gains `PROT_EXEC`,
  at both doors, for every JIT and not just a test (invariant M41).
  Honest about what QEMU can show: TCG invalidates translated code on
  write, so the write-then-execute self-test proves the path runs
  without trapping, not coherence — and removing the PAN bracket
  around the maintenance did not fault under the guard boot either, so
  the bracket is kept for the rule, not for a proof. Hardware is where
  both would be settled. `MAP_FIXED`
  replacement can never substitute for this call — it returns
  demand-zero memory — and libc's thread stacks deliberately keep the
  reserve-and-replace sequence #193 proved (PR #195).

- **The two thread calls the native door still lacked.** After
  `mprotect`, `README` still listed futex requeue and per-thread signal
  targeting as what native threads went without -- both built since
  milestone 10, both reachable only through the Linux personality.
  `SYS_futex_requeue` (94, the compare form only: the native ABI is new
  and need not carry the race glibc abandoned `FUTEX_REQUEUE` for) and
  `SYS_thread_kill` (95, `tgkill` with the process implied, so another
  process's thread is `ESRCH` by construction) close the gap. The unit's
  substance was in libc: `cosmo_cond_broadcast` now wakes one waiter and
  moves the rest onto the mutex, and the report's review found that a
  requeue is not a drop-in for a three-state mutex whose unlock wakes
  only when it finds 2 -- so the condition records its mutex (two words,
  published `SEQ_CST` against `seq`) and waiters relock through the
  contended path, which makes the one waiter a broadcast wakes the head
  of a chain that every unlock carries (invariant L10,
  `docs/libc/invariants.md`). The report's third rule, the broadcaster
  reading the word after the requeue, was removed by its own bug-proof
  passing, and with it the only load through the recorded pointer. The
  measurement libc's own comment
  had deferred: eight waiters, one broadcast, **no** sleep on the mutex
  word against seven for wake-all, on both architectures. Building it
  found a kernel bug: a requeue of a word onto itself re-pushed each
  waiter to the tail of the list being walked, an unbounded loop with
  interrupts off that any program could ask for; counted in place now,
  and that count is how `thrtest` knows its waiters are asleep rather
  than merely arrived. Eight `thrtest` steps, every rule bug-proofed by
  removal with a bounded join reporting the hang; the syscall fuzzer
  gets both calls, `thread_kill` with signal 0 only. Report:
  `docs/audit/next-subsystem-native-thread-door.md` (PR #197).
- **A device removed while it was busy, at last on a real one.** The
  lifetime-and-quiescence work named four windows nothing had ever
  raced; three got an adversary and the fourth — a virtio device
  removed with I/O outstanding — was narrowed to the *unbind
  transition* on a synthetic device, because the machine's only
  virtio-blk is the scratch disk every filesystem test runs on. The
  reason was a machine, not a mechanism: the machine now carries a
  second, 4 MiB virtio-blk that exists to be removed (`QEMU_RMDISK`,
  attached after every function the documentation numbers, so nothing
  moved). `virtio-remove-inflight` fills the driver's slot table by
  construction — a hook leaves the device's finished requests
  unconsumed, because a QEMU device answers in microseconds and the
  natural race finds **nothing** in flight, every run, on both
  architectures — removes the function while a submitter on another CPU
  keeps going, and asserts the protected object: every accepted bio
  completed exactly once with `0`, `-EIO` or `-ENODEV`, the `-EIO`
  count *equal* to what the remove found (64 of 64: no double
  completion, no stranded slot), and nothing completed after the
  boundary the removal stamps inside itself — a stamp the caller takes
  afterwards can be beaten by a callback that completes later and
  numbers itself earlier. Then it brings the disk back with
  `pci_test_rebind` and reads the sector written before the removal,
  which is what says the removal left the hardware sane and what lets
  the test leave the machine as it found it. Nine mutations, including
  `blk_unregister` dropped from the driver's remove (a kernel page
  fault) and a leftover slot completed twice. **And it found the defect
  it was built to find, through review rather than through the test:**
  `vblk_remove` read and cleared the driver's slot table -- with no
  lock, and *before releasing the queue's interrupt* -- then freed the
  ring and the DMA pool that a completion handler would be walking. A
  reset stops the device; it says nothing about a handler already
  inside the driver. The kernel has had the answer all along
  (`synchronize_irq`, and a handler is a quiesce read-side section):
  NVMe releases its vectors before freeing its queues, xHCI calls
  `synchronize_irq` by hand, AHCI disables its interrupt before tearing
  its ports down, and **virtio-blk was the only one of the four in the
  wrong order**. The fix is the order -- `virtq_free`, which releases
  the vector, now precedes the slot walk (invariant **Q11b**) -- and
  the third test pass holds a read-side section across the teardown and
  asserts the removal entered it, the section ended, and only then did
  the walk begin. A first attempt built a private barrier in the driver
  instead, on the mistaken belief that the kernel had no
  `synchronize_irq`; the review that found the defect found that too,
  and the mechanism it wanted was already there. Found on the way and
  repaired here because it blocked the gate: six checks in
  `lockuptest.c` asserted `thread_count() == before` the instant a join
  returned, and the count falls at the reaper, not at the join —
  `docs/testing/flakes.md`. Report:
  `docs/audit/next-subsystem-virtio-remove-inflight.md` (PR #199).
- **File-backed regions: the mappings the constitution requires.** The
  constitution's §14 *must* list has file-backed mappings, shared
  mappings and copy-on-write, and the VMM had two region kinds and none
  of the three: the native `mmap` refused every file mapping with a
  comment that had outlived the VFS ("file mappings arrive with the
  VFS"), and the Linux personality copied a file eagerly into an
  anonymous region, refusing `MAP_SHARED|PROT_WRITE` and handing a
  read-only `MAP_SHARED` mapping a snapshot no later `write()` ever
  reached. Now a file is mapped as a `VM_REGION_FILE` region over **the
  page cache's own frames**: a shared mapping and `read()`/`write()` are
  one frame, coherent in both directions with nothing to synchronise;
  a private mapping is copy-on-write, per page; every page is
  demand-paged. The fault runs in two phases under the order
  `vnode → pagecache → vm_space` with the install **under the cache
  mutex**, so a truncate or a write-back on the same file is serialised
  against it without a third mechanism, and the region is found again
  by what it maps -- vnode, index, sharing -- before anything is
  installed. Building it found that both filesystems trim the cache
  *before* they lower the size, so the cache keeps a bound for that
  window. Dirtiness is a write fault, not a hardware bit: a shared
  page's PTE gains write only in the fault handler and write-back lowers
  it before the bytes are read for the disk. A cache frame is referenced
  once per PTE; reclaim skips a referenced frame; truncate unmaps before
  it frees; and every process exit checks `file_pages == 0` as it
  checks `anon_pages`. `SIGBUS` past the end or on a read that fails;
  `maxprot` so a shared mapping of a read-only fd cannot be made
  writable; `msync` at both doors (`SYS_msync` 96, `LX_msync` 26);
  `COSMO_MAP_SHARED`/`COSMO_MAP_PRIVATE` with the native refusal rules
  (`SHARED|ANONYMOUS` is `EINVAL`: there is no `fork`, so nobody to share
  with). The dynamic linker's mappings became demand-paged copy-on-write
  mappings of the same files, with the existing `lxtest` dynamic cases
  as their regression suite. An `mmap` section of `init --selftest`
  proves the coherence both ways, **the first shared memory between two
  processes in this system** (a spawned child writes a byte the parent
  reads), copy-on-write per page, the rights, the native rules, `SIGBUS`
  past the end and under a truncate (children, by status), the
  address-space limit, a leak cycle whose exit runs the count check,
  and on cosmofs that `MS_SYNC` writes exactly the dirtied page and a
  write after it faults and is written again; three kernel tests hold a
  fault between its phases through an event-driven seam while another
  thread installs the same page, unmaps the range, or replaces it with
  another file (nothing installed, one frame, the other file's byte),
  make a cache miss's read fail under a mapping (`SIGBUS`), and pin a
  frame against a forced reclaim. Nine mutations, each run: the
  write-back not lowering PTEs and the fault marking nothing dirty fail
  the same section on *different* checks (the counter tells them
  apart); a frame installed without its reference is caught by the
  poisoner with the section's own byte in the dump; a truncate that
  frees before unmapping dies on the frame-count assertion; the bound alone survived, as the report declared in advance (the window is inside a filesystem's truncate and no seam sits there); the re-find by kind alone let a held fault install one file's page under another file's name, which only the third held-fault variant could show; `maxprot` ignored and `SHARED|ANONYMOUS` accepted each failed their probe. **And self-review found what the report had not**: `mprotect` on a private mapping raised a read-only cache frame to writable, so a write after it went through to the file; the rule is per frame now -- a cache frame's PTE never gains write from `mprotect`, only a copy-on-write copy does -- with its own check and its own mutation. Review of the build found three more, each fixed with a check: the copy-on-write path that replaces a present frame did not consult `COSMO_RLIMIT_MEM`; a `write()` into a page some mapping executes from changed instructions with no cache maintenance, so the cache now synchronises by the frame's kernel alias; and the Linux door validated no mapping type.
  Invariants **M42**--**M44**, **V33**; 366 self-tests on both
  architectures. Report: `docs/audit/next-subsystem-file-regions.md`
  (PR #201).
- **A futex keyed by what the word maps.** The file-regions unit gave
  two processes one page and left them no way to wait on it: the futex
  was keyed by address space, so a sleeper on a word in a shared page
  was invisible to a wake from another process on the same word --
  nothing refused, the wake found nobody -- and the Linux door masked
  out `FUTEX_PRIVATE_FLAG`, the one bit that says which kind a futex is,
  so a musl process-shared mutex in a shared page was the program that
  broke. Now a futex's identity is what the word maps: the space and the
  address for a word in the process's own memory, the vnode and the
  file offset for a word in a `MAP_SHARED` file mapping, with the one
  vnode reference the waiter holds for the vnode its current key names.
  The VMM classifies under the space lock and skips the walk entirely in
  a process with no shared mapping, so libc's mutex pays one load; the
  Linux flag is honoured both ways; the native calls always classify,
  on the native rule that the kernel does not ask the program what it
  can see. The whole change to the futex is its hash and two match
  lines; the sequences and the compare-then-enqueue that L4 rests on
  are untouched, and a requeue that changes the key exchanges the
  reference -- one add of as many references as waiters moved, under
  the bucket locks, the old ones put after them -- which three review rounds on the report
  sharpened from "the reference travels with the waiter" to a rule that
  survives an unbounded chain of requeues with one slot. The `mmap`
  section proves the two-process wait (**the first wait across two
  processes in this system**, the parent counting the child asleep
  through a requeue of the word onto itself, a count that crosses the
  boundary only if the key does), the wake before the sleep, private
  stays private, unmap under a waiter, requeue across kinds and onto a
  shared word that then goes, and a double requeue through two files
  with the first released between; `lxtest` proves the flag both ways
  on a shared page with clone threads. Building it found that the
  file-backed page fault ran with interrupts masked, as every trap
  enters -- the anonymous arm never minded, the file arm sleeps and
  shoots down, and the file-regions unit's own tests never contended
  the cache mutex, so the assert never fired until this unit's did:
  the arm now runs with interrupts as the interrupted context had them.
  Seven mutations, each run: the key by space alone and the counter's
  test inverted each lose the two-process wake (the child times out,
  the count never crosses); the flag still masked fails all four
  `lxtest` checks; the counter not decremented panics at the first exit
  of a process that shared; the old references not put after a requeue
  leak the first file's vnode, which the double-requeue's page count
  sees; the moved waiters' references not taken panics on a released
  vnode; and the reference not taken at classification survives, as the
  report declared in advance. Bench: a wake costs 2.0 / 3.9 us with no
  shared mapping on x86-64 / AArch64, 3.9 / 6.6 us with one, and a
  cross-process round trip 132 / 145 us. Invariant **I7**.
  Report: `docs/audit/next-subsystem-shared-futex.md` (PR #203).
- **The count that could wrap, and the hold that held only at the door.**
  `virtio-remove-inflight`'s held pass found **0** in flight twice in
  CI, on branches that touch no driver, with every bio completed `0`
  and the pass over in 30 ms. The cause was the test's own count: the
  submitter counted an accept after `blk_submit` returned while the
  completion callback on the other CPU had already counted the
  completion, so `accepted - completed` -- two unsigned words --
  wrapped for that instant, the wait for a full table exited at once,
  and the remove walked an empty table. The accept is counted before
  the submit now, and the pass asserts `completed <= accepted` on every
  turn of its loops, completed read first and both atomically, from
  the test thread while the submitter runs on the other CPU; the worst
  case of the old order fails that assertion within a millisecond
  (PR #206). Reading the first sighting also found a real hole in the
  test's seam, closed on the way (PR #204): the hold that parks a
  device's finished requests was checked once at `vblk_done`'s entry,
  so a handler already inside its pop loop when the hold landed kept
  popping. The check runs before every pop now, and a fourth pass,
  `held-inside`, builds that moment rather than racing for it -- every
  hold in it stored from a completion callback, the parked requests
  known to be finished at the device by an exact seam (`unconsumed`:
  used entries not yet popped) instead of a wait; with the check back
  at the door it fails deterministically. The hole was real and was
  first taken for the cause; the second sighting, on the driver with
  the hole closed, is what named the count. `docs/testing/flakes.md`;
  `docs/kernel/device/testing.md`; the #199 report's banner, items 11
  and 12.
- **Unix domain sockets: a name in the filesystem, and a handle that
  rides in a message.** Since the service manager was built the README
  has said "a named pipe and a unix socket — are both things this
  kernel does not have"; the second exists now, and the `mknod` the
  first needs with it. A third family in the socket object
  (`COSMO_AF_UNIX`, dispatched inside the socket layer, so no door or
  rights table learns a new kind): a stream connection is the pipe's
  bounded queue twice, a datagram socket one such queue, a listener a
  backlog-bounded queue of connections made at `connect` -- the client
  writes before anyone accepts and the bytes wait. A name is a
  `VNODE_SOCK` node made by the new `mknod` vnode operation (ramfs;
  cosmofs has no on-disk type and refuses), mode 0755, owned by the
  caller, the node's mode the access control for connecting, `open`
  answering `ENXIO`; or an abstract name keyed by the caller's **root**,
  so a jail sees only its own. A message carries bytes, a name and
  handles: a handle rides under spawn's transfer rule, factored into
  one function both callers use, and arrives with the rights the sender
  named, installed in order until the first refusal (`HTRUNC`); a unix
  socket does not ride (the cycle Linux garbage-collects is refused,
  and the collector named as the unit that would lift it). `socketpair`,
  `SO_PEERCRED`, `sendmsg`/`recvmsg`; the Linux door's `AF_UNIX`,
  `sockaddr_un` in its three forms, `SCM_RIGHTS`, `MSG_CTRUNC`,
  `socketpair`. **Building it found two things.** A waiter on another
  socket must hold no reference to it: a connector blocked on a full
  backlog that held the listener kept it alive past its last handle,
  and the wait depended on a release the wait prevented -- so such
  waiters sleep on one generation queue and resolve the name again
  (invariant **I8**). And the Linux door's `pipe2` and `openat`
  installed handles with no owner rights, so no Linux descriptor could
  ever have been passed; they carry them now. Six self-tests (a stream
  end to end, datagrams, names, handles, a two-CPU close race,
  readiness), a `unix` section of the user suite (a child on the other
  end of a pair, a file handle across it, `SO_PEERCRED` naming the
  child, a uid-1000 child refused by the node's mode, a jailed child
  reaching neither the abstract name nor the path), `lxtest` rows;
  nine mutations, each caught by a named test or, for the reference
  rule, by the deadlock it exists to prevent. Bench: a one-byte round
  trip to a child costs 121 / 147 us over a unix pair on x86-64 /
  AArch64 against 140 / 181 over two pipes. Invariant **I8**; 372
  self-tests on both architectures. Report:
  `docs/audit/next-subsystem-unix-sockets.md` (PR #207).
- **Named pipes: a pipe with a name, and files that can be waited
  on.** The other half of the sentence the unix-sockets unit left: a
  `VNODE_FIFO` node made by the new `SYS_mknod` (100) through the same
  `mknod` vnode operation (ramfs; cosmofs and procfs refuse), behind
  which sits the pipe's ring -- split from its two end objects, which
  became one client of it, with `ipc-pipe` unchanged as the proof. The
  ring is made by the first open and freed by the last release, and
  its reader and writer counts are the live **opens** of each side, so
  the pipe's own end-of-file and `EPIPE` rules follow from them
  (invariant **I9**). Open is POSIX's: read-only waits for a writer
  (one that opened since the reader joined, even if it has closed
  again by the time the reader runs: the other side's open generation,
  not its count, which lost exactly that writer),
  write-only for a reader, `O_NONBLOCK` (`0x0800`, new to the native
  `open`) makes the first return at once and the second `ENXIO`,
  `O_RDWR` never blocks; the wait is killable, and an open that fails
  -- killed, refused, out of memory -- takes back its count and any
  ring it made, because the VFS runs release only for an open that
  succeeded. Non-blocking mode is per open, as POSIX has it. For it,
  **a `struct file` can now say whether it would block**: three
  optional `vnode_ops` (`ready`, `poll_wq`, `set_nonblock`) that the
  file kobject type delegates to, so `ioready`, `setnonblock`, `poll`
  and the async ring work on a FIFO handle; `chrdev_ops` gained the
  same three and no device set them yet (the terminal and the tap do
  since PR #211). The Linux door's
  `mknodat` (`S_IFIFO`; `S_IFSOCK` `EINVAL`, the rest `EPERM`) and an
  `O_NONBLOCK` that reaches the kernel; libc `mkfifo`; a `mkfifo`
  coreutil and a FIFO in the shell test (a pipeline whose two commands
  meet on the name, since this shell runs `&` in the foreground without
  job control and opens redirections before it spawns). One kernel
  self-test (`ipc-fifo`: both open orders from a second thread, the
  non-blocking rules, per-open mode, two readers and two writers, an
  unlinked FIFO, and a real process killed inside its open, the ring
  counted before and after every case), a `fifo` section of the user
  suite, `lxtest` rows; nine mutations, each caught by a named check.
  Bench: a one-byte round trip to a child costs 167 / 197 us over
  two FIFOs on x86-64 / AArch64 against 150 / 182 over two pipes in
  the same runs: the same ring, plus the file layer. 373 self-tests on
  both architectures. Report: `docs/audit/next-subsystem-named-pipes.md`
  (PR #209).
- **Devices that can be waited on: readiness for the terminal and the
  tap, and `select` for the Linux door.** The named-pipes unit gave a
  `struct file` and `chrdev_ops` the three readiness operations and
  wired no device; this unit wires the two that block. `/dev/console`
  and `/dev/tty` answer what the console object answers
  (`tty_read_ready`, the readers queue), and `/dev/tty` for a caller
  with no controlling terminal answers `ERROR`, which is what its
  read's `ENXIO` looks like to a poller. `/dev/net/tap` gains a wait
  queue its transmit wakes and **a read that blocks unless the open is
  non-blocking** -- the one contract change, from "0 when none, the
  owner polls" to Linux's tun; `vmctl` opens it `O_NONBLOCK` and is
  otherwise unchanged. A device's per-open non-blocking mode is the
  open file's `O_NONBLOCK` flag through two small VFS helpers, so
  nothing is allocated per open. With that, an asynchronous `READ` or
  `POLL` on the tap parks until a frame is transmitted, which is the
  constitution's "async I/O must work for devices" shown for the first
  time. The Linux door gains `select` (x86-64) and `pselect6` over
  `io_poll` -- musl's `select` is `pselect6`, so every `select` caller
  had been getting `ENOSYS` -- with Linux's own set membership and one
  documented deviation: the except set (`POLLPRI`) is always clear,
  because no object in this tree reports a priority event. Two kernel
  self-tests (`tty-devready`, `tap-ready`: readiness against the read,
  a poll woken by a fed line and by a transmitted frame, per-open mode,
  a process killed inside the tap's read releasing the tap only after),
  a `devices` section of the user suite, `lxtest` rows including a
  `select` over the tap and a UDP socket; eleven mutations, each caught
  by a named check. Bench: a frame written reaches a `READ` parked on
  the tap in 315 / 165 us on x86-64 / AArch64, against the 2 ms
  poll interval, floored to a tick, that `vmctl`'s loop imposes on every
  host-to-guest frame today; `pselect6` costs 4371 / 4373 ns per call
  on one descriptor against `ppoll`'s 16423 / 14205. Invariants **V34**
  (vfs) and **N23** (network); 375 self-tests on both architectures.
  Report: `docs/audit/next-subsystem-device-readiness.md` (PR #211).
- **A migration that can land: declared per-CPU claims, a lock order
  lockdep can see, and a migrator that moves one thread.** Thread
  migration was built and removed once because the tree held per-CPU
  assumptions nothing declared; this unit is the prerequisite, not the
  balancer (`docs/audit/next-subsystem-percpu-migration.md`). The rule
  (scheduler S25): a per-CPU answer is kept only while the thread cannot
  move -- preemption disabled, interrupts off, interrupt context, or an
  affinity of one CPU -- and `preempt_disable()` is the migration
  barrier, since a thread with preemption disabled is never READY and
  only READY threads move. Debug builds check the rule in `this_cpu()`
  and `arch_cpu_id()` and panic naming the call site; `raw_this_cpu()` /
  `raw_cpu_id()` are for the current thread, an asserted-zero count, or a
  diagnostic, each with its reason; `PERCPU_WARN=1` lists every site
  once instead (the sweep's form). The sweep named 113 sites on x86-64
  and 133 on AArch64; seventeen were claims a migration would break,
  `schedule_internal` reading its own per-CPU block before the run-queue
  lock first among them -- the corruption that removed the first
  balancer, named -- and the EL2 hand-back on AArch64; all are fixed by
  making the read happen where the rule holds. Each run queue's lock is
  its own lockdep class (a static name table), so two of them in
  increasing CPU-id order is an order lockdep checks (S24, real now).
  `sched_migrate(t, cpu)` and `sched_migrate_from(from, to, &moved)`
  move a READY, non-current thread under both locks and say *which*
  check refused; the woken-before-blocked window (READY, queued, still
  `rq->current`) is refused by identity (S26). `make test-chaos` boots a
  `SCHED_CHAOS=1` debug kernel whose tick moves a ready thread to
  another CPU every fourth tick, on every CPU, through the whole suite
  and the user-mode sections, requiring its tally line; CI runs it on
  both architectures. Five tests (`percpu-claim`, `lockdep-rq-order`,
  `sched-migrate`, `sched-migrate-refuses`, `sched-migrate-stress`: about
  3,500 moves in 200 ms on x86-64, 8,000 on AArch64), 380 self-tests on
  both architectures. Not in this unit: the balancer, which is the next.
  (PR #213)
- **A balancer that pulls, and a load that can see the thread already
  running.** The migration primitive moved threads only when a test or
  the chaos migrator asked; nothing in a shipped build moved one. This
  unit is the policy (`docs/audit/next-subsystem-load-balancer.md`).
  Measured first: twice as many threads as CPUs, created one at a time
  so the rotation places them one per CPU, then every other one released
  -- the runnable set lands two-deep on half the CPUs, the other half
  stays idle for the whole run, and the machine does 53% of the work it
  could on x86-64 and 60% on AArch64 (40-47% lost across four boots).
  `sched_cpu_load(c)` is that queue's `nr_running` plus the thread it is
  running unless that is its idle thread (S29): `nr_running` counts the
  ready list and `schedule` dequeues what it runs, so a CPU saturated by
  one thread reported the same zero as an idle one, to `pick_cpu` as
  much as to anyone. Balancing is a **pull** (S27) from `sched_tick`
  after its own unlock: an idle CPU with an empty queue looks every
  tick, a busy one every `SCHED_BALANCE_TICKS` (16, 64 ms), and one
  thread moves when the busiest CPU is at least two ahead (S28) -- one
  is the steady state of an odd thread count, and a CPU running one
  thread with an empty queue is at load 1, so its thread is never
  dragged to an idle CPU to arrive cold. The scan reads other queues
  without their locks and is a hint; `sched_migrate_from` re-decides
  under both locks and picks the thread itself. **It cannot move a
  thread that is time-slicing**: two compute-bound threads on one CPU
  alternate by preemption, so the one in the queue always carries
  `THREAD_FLAG_PREEMPTED` and S26 forbids moving it -- found by the
  hysteresis test, which passed under a deliberately broken threshold
  because the thread it wanted moved could never move. So the balancer
  corrects an imbalance as work becomes runnable, not once it has
  settled into alternation. `SCHED_BALANCE=0` compiles it out and is how
  the tests prove it; the boot prints its tally and `sched_dump`'s
  per-CPU line carries the load. Four tests and a benchmark
  (`sched-load`, `sched-balance-pull`, `sched-balance-hysteresis`,
  `sched-balance-affinity`, `bench-balance`: the alternate round reaches
  99-108% of the *balanced* round -- the same threads unpinned, spread
  because creation order happened to do it, which differs from it in
  exactly one thing -- against the 53% the report measured without the
  balancer; the pinned figure is reported beside it and is not what the
  assertion is against).
  (PR #216)
- **A back-connection that survives one reset.** `net-harness` failed
  seven CI jobs on 2026-09-22 alone, across four pull requests and
  `main`, two of which changed only documentation -- and the defect is
  not in this kernel. QEMU's user-mode networking resets the guest's
  half of one connection while keeping its own half open and answering a
  probe through the same instance a millisecond later; the guest is
  correct from first SYN to final reset, verified against a packet
  capture. Three units localised it and what is left is in slirp's
  source (`docs/audit/next-subsystem-nettest-retry.md`). So the guest's
  back-connection now runs the exchange up to three times on fresh
  sockets. The bound is a **failure**, not a fallback: exhausting it
  fails the test exactly as one reset did, printing
  `client failed every attempt (3 of 3)`. Every attempt prints the full
  diagnostic block the earlier units built, and both outcome lines name
  the attempt -- `client ok (attempt 2 of 3)` -- so a recovered boot is
  still a sighting the same grep finds, and `docs/testing/flakes.md`
  counts it among the recovered ones rather than losing it. A retry that
  hid the flake would be worse than the flake. The host harness needed
  no change: since PR #177 it accepts eight connections and picks the
  one that delivers the request. `make test-harness-retry` builds a
  `HARNESS_BREAK=1` image whose first attempt is shut down from inside
  the guest after its connect, so the retry runs on every boot of that
  build instead of one in twenty, and the runner requires both halves --
  that an attempt was broken and that a later one carried the exchange.
  (PR #218)
- **A program's text belongs to the file, not to each process that runs
  it.** The loader mapped every `PT_LOAD` as anonymous populated memory
  and copied the image in, so two processes running one binary held two
  complete copies of its text and every page of every segment was
  allocated whether or not it was ever touched
  (`docs/audit/next-subsystem-elf-shared-text.md`). Measured on `init`
  by spawning copies and subtracting free-frame counts: **89 pages per
  copy, the fourth costing exactly what the first did**. A `PT_LOAD`
  that is not writable and has no zero tail now comes from the file's
  page cache, shared, so every process running the program maps the same
  frames -- with `maxprot` excluding `W`, which is what stops a later
  `mprotect` from making shared text writable. The segment's zero tail
  is demand-paged rather than populated, because an anonymous page
  arrives zero. **89 pages per copy became 40, then 16**, identically on
  both architectures. Shared text makes a running program's instructions
  the file's, so a write to a file being executed is `-ETXTBSY`
  (invariant **P30**) -- and *busy* is a property of the page cache's
  mapping list, not a counter beside it: the record is linked there when
  the mapping is made and unlinked before its vnode reference goes, and
  the check is taken under that list's lock by a writer already holding
  the vnode's, so the answer and the write are atomic against a mapping
  being created. `VM_MAP_TEXT` is passed by the loader and by nothing
  else, because a program that maps a file executable and writes to it
  deliberately is a different thing the page cache already serves. Four
  tests: one physical frame for two address spaces, the per-copy cost,
  `PROT_WRITE` refused on shared text with the zero tail reading as
  zero, and all three doors a file's contents can change through -- a
  write, a truncate, and a writable shared mapping -- refused while a
  program runs and allowed once it exits, with a private writable
  mapping allowed throughout as the control and the text mapping
  refused in the other order too. Demand-paging the zero tail also gave a multi-threaded program
  its first pages two threads could fault at once, and the anonymous
  fault panicked when they did: the flags a fault carries are the
  hardware's snapshot from when the trap was raised, so both threads
  believed the page absent and the loser mapped over the winner. The
  page table is the authority now -- asked under the space lock
  immediately before the install, exactly as the file-backed fault has
  always re-found its region (invariant **M45**, test
  `vm-anon-fault-race`). (PR #221)
- **A held walk: the working-directory race becomes a proof**
  (`docs/audit/next-subsystem-cwd-hold.md`). The cwd-ref unit fixed a
  use-after-free with a reference taken for the length of the walk, and
  guarded it with a test that passed when the fix was removed -- a
  window a few instructions wide against a whole path walk. Measured
  first: with the bug put back at the native `open` and every freed
  vnode poisoned, the test catches it in **one x86-64 boot of five** and
  no AArch64 boot of three, which corrects that unit's record that a
  poisoned run passes, and says why: nothing in the tree poisoned a
  freed vnode, so a walk that outlived its reference read a plausible
  directory. Now it reads `0x5a`, in debug builds, as freed frames
  already do. And the interleaving is no longer left to chance: a seam
  in `walk_parent`'s relative branch -- the one line every relative walk
  from every caller shares, since `vfs_open` never enters `resolve()` --
  holds a walk of the armed process with its pointer in hand until that
  process's `chdir` has published and put, with `chdir` waiting for the
  hold **before** it publishes so the held walk has necessarily captured
  the directory being replaced. Both waits are killable and bounded. The
  swapper records the old directory's count before its put: **two** in
  the pass that removed the directory (the process's and the walk's) on
  a correct kernel, one with the fix removed, where the walk then resumes
  on the poison and the kernel panics by name. Two racers, one per door
  -- the Linux door had no test of this at all -- each run once per pass
  with the seam rearmed, every claim a count the seam read rather than a
  flag the code under test set. **Two mutations survived the first round
  and both said the test was weak, not the rule dead**: the release
  order derived on the walk's resume could not tell a release a few
  instructions before the put from one after it, because the woken walk
  loses that race every time, so the releasing side now reads the count
  at the instant it releases; and no racer had the swapper arrive first,
  so a third pass starts the walker only once the seam itself says the
  swapper is waiting inside `chdir`. A `chdir` in a single-threaded
  process registers no swapper, because it has no walk to race.
  Invariant **V35**; P29 gains its proof. (PR #224)
- **`tcp-pcb-timer-free` could park its callback above its own armer,
  with nothing left to release it.** Twice on 2026-09-23, in the same
  slot after `net-lo-udp`: a hard lockup at ten seconds once, a TLB
  shootdown unanswered at one second once. The armer arms a 1 ms timer
  and must exit on its CPU before the next tick; when it did not, the
  callback spun in interrupt context above it, the test's join of the
  armer -- made before the releaser existed -- never returned, and the
  releaser was never made. Made deterministic by having the armer linger
  two ticks on purpose, which reproduced the hard lockup to the line on
  the first boot; fixed by creating the releaser before arming and
  joining the armer after the release, with the callback's CPU recorded
  and asserted. (PR #225)
- **A placement is inserted under the hold that chose it.** `mmap(NULL,
  ...)` at either door chose a range under one hold of the space lock and
  inserted it under another, and the range belonged to nobody in
  between. Measured by running the syscall's own two calls from kernel
  threads on one space: **about half of all concurrent placements lost**,
  on both architectures, with `-EEXIST` for a request that named no
  address -- which is how a `thrtest` thread start failed on a
  documentation-only rebase, once the `MAP_FIXED` unit had removed the
  libc retry that used to absorb it. Both doors now choose and insert in
  one hold (`vm_user_map_anon_free`, `vm_user_map_file_free`), two
  attempts from the hint and then the base with `-ENOMEM` the only
  answer that moves between them; the file form inserts its region
  claimed before its record goes on the vnode's list, because truncate
  reads the base from there. `vm_user_find_free` stays, advisory, for
  the two callers that may use it. Invariant **M46**, the fixed path's
  M40 made whole; `mmap-place-race` and a racer at each door, rate-based
  and said so, at a rate that cannot hide. (PR #227)
- **A directory descriptor names a directory.** Every `*at` call in the
  Linux personality answered a real directory descriptor with `ENOSYS`,
  on the stated premise that the VFS could not resolve from one -- it
  always could, every entry point takes a start -- and `fchdir` was not
  in the table. Measured before the change: `openat`, `newfstatat`,
  `faccessat`, `readlinkat`, `symlinkat`, `mkdirat`, `mknodat`,
  `unlinkat`, `renameat` and `fchdir` all refused, on both
  architectures, which is every tree walker failing the moment it
  descends. One resolver replaces the refusal at nine sites and
  references the descriptor's directory before letting go of the
  descriptor (V35), demanding the handle's `READ` right to look a name up
  and `WRITE` to change an entry, so a directory handle delegated
  read-only stays read-only -- including what is opened through it (a
  directory opened at either door carries both, masked by the rights of
  the descriptor it was opened through); `renameat` resolves its two names from two directories through
  `vfs_rename2`; a directory file remembers the path it was opened by, at
  both doors, **only if that name walked with no symbolic link reaches the
  same directory** (since the cwd-name unit, PR #232, the name its open's
  own walk took, so a directory opened through a link has one), and
  `fchdir` publishes the name with the vnode as `chdir` does. Review of the first build found the missing rights, a
  child directory opened through a narrowed one regaining them, the
  incoherent name and a failed `chdir` stranding the held-walk seam's
  swapper; each has a test. Invariant **P31**; `lxtest` checks every call
  against a real descriptor by where its effect lands, not merely that it
  succeeded. (PR #229)
- **`tcp-pcb-timer-free` holds only its own connection's callback.** Its
  test hook held the next TCP timer callback of *any* connection, and
  once, on the dirfd unit's branch, a connection an earlier test had
  left behind fired first and was held in the test's place: the test's
  close had nothing to wait for and the test failed after five seconds
  with its CPU's tick stalled. `tcp_test_hold_callback` now takes the
  pcb to hold, `timer_kick` holds only that pcb's callback and counts
  any other it lets through, and the test arms a decoy connection's
  timer one tick before its own on every boot, so the sighting's shape
  is certain rather than waited for. With the hook back to "any pcb",
  the decoy is held and the test fails. (PR #230)
- **A working directory's name is the path the walk took.** `chdir`
  published a lexical normalisation of its argument with the vnode the
  walk reached; through a symbolic link the two named different
  directories, and after `chdir` through a link and `chdir("..")`
  `getcwd` answered `/tmp` while the process stood in `/tmp/clp` --
  measured at both doors on both architectures
  (`tools/chdir-link-probe.py`). The walk now keeps the name it took
  when asked (`vfs_lookup_named`): each component entered as a
  directory, links replaced by where they led, `..` removing one. `chdir`,
  a spawn's `cwd` and a directory file's name for `fchdir` all publish
  it, so `fchdir` of a directory opened through a link now succeeds with
  its own path where the dirfd unit refused it. The same probe found
  `chdir("..")` from `/proc/<pid>` was `ENOENT`; procfs's process
  directories answer `..` now, and `/proc/self` is a symbolic link to the
  reader's pid, so no name in the tree means different directories to
  different processes. Invariant **P32**. (PR #232)
- **Mount and unmount name what the caller's path names.** Every path
  call resolves a relative path from the working directory except two:
  `mount` and `umount` resolved their target from the root, so from
  `/tmp` a mount on `mrel` covered `/mrel` -- measured on both
  architectures (`tools/mount-rel-probe.py`) -- and the matching unmount
  removed the same wrong mount, so return codes looked fine. Found while
  taking up an inventory row that wanted a test for the
  one-unmount-at-a-time guard "through a relative path from inside the
  mount": that path did not exist. `vfs_mount_at` and `vfs_umount_at`
  take a start and the two calls pass the cwd; `vfs-umount-once` then
  fires the guard for the first time, with a held maintenance pass
  keeping the first unmount in its drain and a second from inside
  refused `-EBUSY` at once. P27 names the two calls. (PR #234)
- **The balancer's test asserts what the balancer promises.**
  `sched-balance-pull` failed five CI runs in two days under the chaos
  migrator, on branches that did not touch the scheduler. Measured: every
  spread takes under 40 ms and a miss never recovers; the miss is two
  spinning workers alternating on one CPU, and a spinning pair built on
  purpose is never separated -- an idle CPU is refused some five hundred
  times a second, because S26 forbids moving a thread that may have been
  preempted between the two instructions of a per-CPU access -- while a yielding pair is separated in
  milliseconds. The test had been asserting a race: that the balancer
  pulls a spinner before its first preemption, which one chaos move lost
  by the rules. Its released workers now yield, so it asserts the
  contract, and `sched-balance-pair` asserts both halves of the
  mechanism. No kernel code changed. (PR #236)
- **`sched-balance-pair` read a worker that had not run as "on CPU 0".**
  After #236 merged, the test failed once on aarch64 with its spinning
  pair "separated": an instrumented run found three such rounds in 25,
  each after 0 ms and with no migration at all. A worker's recorded CPU
  started at zero and was first written in its loop, so a worker still
  on its way there looked like one on CPU 0. It now starts at a value no
  CPU has, the premise waits for both workers to have written the
  pair's CPU, and the pull test's counter skips an unrun worker (which
  had been a possible false pass). Sixty rounds then: none apart. (PR #237)
- **The lockup sampler's bound is a count of waits, not a stopwatch.**
  `lockup-sample-busy` asserted that two CPUs that cannot answer cost
  the sampler one 5 ms timeout, by timing it: under 7 ms. It failed ten
  times in eight days at 88-241 ms. Measured (`tools/lockup-busy-probe.py`):
  quiet, one sample takes 5.00-5.12 ms; under host load the excess is
  time the virtual CPU did not run, most of it in one gap between two
  clock reads. And on x86-64 the "masked" targets answered by NMI, so the
  claim had never been exercised there. The sampler now reports, per
  call, what it did -- claim attempts, waits armed, the interval armed
  (`lockup_sample_all_info`) -- and can be asked, for that call alone, to
  send the ordinary interrupt so masked targets cannot answer on either
  architecture; the test checks one wait of exactly the timeout, and the
  loser's "refused at once" as an order plus a single claim attempt. The
  remaining time bounds are 1 s hang guards. (PR #239)
- **The aarch64 console no longer stops taking input.** Three times on
  CI, an aarch64 release boot's shell stopped echoing mid-line right
  after a job event and never recovered. Provoked on purpose
  (`tools/console-stall-probe.py`), it stalled in 13 of 20 boots. Looked
  at from outside, the guest was idle and ticking, and the PL011's
  receive FIFO was full with its interrupt enabled but none pending. The
  receive handler drained the FIFO and then cleared the interrupt, so a
  character arriving between the two lost its interrupt, and QEMU raises
  none for the characters behind it. The handler now clears first and
  drains after (T16). A new self-test, `console-rx-clear`, uses the
  PL011's loopback to put a byte into the FIFO just after the drain, and
  fails with the old order on every boot. The shell harness's release
  boots also run six cycles of a background job exiting as a line is
  typed. (PR #241)
- **The operator can see why a guest's flows are refused.** A guest that
  fills its share of NAT's table or the firewall's has every new flow
  dropped. Before this, nothing an operator could read changed when that
  happened (`tools/net-visibility-probe.py`): a guest was refused 232
  flows while the control snapshot stayed byte-identical and the log
  silent, and the counters were read only by the self-tests. The
  `/dev/net/tapctl` snapshot, now version 6, lists every live NAT and
  firewall flow, opener to peer, with its NAT identity, established flag
  and time left, beside the shares and the refusal counters. `vmctl
  flows` prints them. The counters were split first, one cause each:
  three of them had lumped a full share with a full table, and one
  counted something that was not a refusal at all. Port-forwarded TCP
  flows can now become established, and only when the handshake completes
  in order: the guest's SYN-ACK, then the client's ACK. A client's
  unsolicited ACK can no longer hold a guest's share for the long timeout.
  Before, they never became established, and the table kept them for 30 s
  instead of 300. Invariant N24: a flow is listed
  exactly when its share counts it. (PR #243)
- **A completion's waiter no longer leaves while `complete()` is still
  inside it.** An aarch64 debug boot on `main` panicked in `spin_unlock`
  during NVMe probe: the driver's `admin_cmd` polled `completion_done` and,
  once true, returned without the handshake `wait_for_completion` does, so
  the next command reused the stack frame while the interrupt handler still
  held its completion's lock. `wait_for_completion_timeout` now does the
  handshake, and the four polling drivers (NVMe, xHCI, AHCI, USB) wait with
  it wherever an interrupt completes the command. The one poll left is
  NVMe's no-vector fallback, where the waiting thread completes the command
  itself, so no other CPU can be inside `complete`; the normal path never
  reaches it. Invariant S30; the
  `completion-timeout` self-test lingers a completion from another CPU and
  requires the lock free on return, and `tools/nvme-admin-probe.py`
  reproduces the exact panic on demand. (PR #245)
- **The vGIC queue test holds in both interrupt orders.**
  `el2-guest-irq-queue` failed on aarch64 CI's GIC boot five times. The
  host refills its one list register only at vCPU entry, so any exit
  between the guest's EOI and its heartbeat puts a pending interrupt
  first. Both orders are correct, and the test asserted one of them in two
  places, of which a fix had removed only the first.
  `tools/irq-order-probe.py` forces that exit in all nine guests that take
  an interrupt, and found the remaining assertion to be the only one of
  its kind in thirteen tests. Both halves now go through one helper that
  accepts a heartbeat while the interrupt is pending. The test also runs on
  two more guests, `guest_irq_exit` (the interrupt always first) and
  `guest_irq_hb` (the heartbeat always first). So both orders happen on
  every boot, and an assertion of either fails at once. (PR #247)
- **`sched-migrate-stress` asserts what migration promises.** It failed
  twice on aarch64 CI with "a worker made no progress under migration".
  `tools/migrate-stress-probe.py` named the worker: in every case it was
  READY and first ran after the 200 ms window closed, and no thread was
  lost. The test's migrator re-picks the thread it just moved, because the
  policy takes the tail and a move enqueues at the tail; one worker was
  moved 250 times before its first round. The test now runs in three
  phases: stress, stop the migrator, then require every worker to run
  again. A late starter makes the old window assertion fail on every boot.
  A worker that never leaves is named rather than joined, with its storage
  left to it. "Migrate at most once between runs" was measured and
  rejected. (PR #249)
- **A test's process is named, not counted, and nothing a test spawns
  outlives it (P33).** `run_module`'s `process_count() == before` failed
  in three tests (`dev-tty-none` on CI, `signal-group`, `tty-isatty`), and
  each time the cause was the test before. The reaper completes an exit
  before it drops the exited thread's reference, so a test could return
  with its process still in the table, and the next test counted it and
  watched it leave. `tools/proc-settle-probe.py` reproduced the CI failure
  on every boot by delaying one pid's reap, and named the twelve tests that
  return early. `run_module` now waits for its own pid (`process_present`).
  The runner waits up to two seconds after every test for the table to
  empty and fails, by name, a test that leaves a process.
  `process-gone-order` forces the CI order with a reap hold armed by pid.
  Also found, for the next unit: an exited process keeps its address space
  until its last reference drops, so `waitpid` can return while the
  child's binary is still busy. (PR #251)
- **An exited process has no address space (P34), and tearing one down
  steps over what was never used (M47).** `waitpid` reaped a child as
  soon as it was `EXITED`, but the child's address space, and the text
  mapping that held its binary busy, went only when its last reference
  dropped. Unforced, a program that waited for a child and rewrote its
  binary was refused `ETXTBSY` 10 times in 4,200. The space now goes
  first in `process_last_thread_gone`, before `EXITED` is published.
  Placed after, a parent already looking still reaped mid-teardown. That
  needed the teardown cheap: it queried every page of every region (the
  8 MB stack reservation is 2,048 of them) and shot down each chunk of a
  space nothing runs, 5.7-18.1 ms a process. A dying space's tag is now
  invalidated first; its teardown shoots down no chunk and steps over
  absent tables (`arch_mmu_absent_span`, both architectures).
  `exit-space-order` holds an exit between the teardown and the publish
  and finds the binary writable; `vm-teardown-absent` counts the pages a
  teardown queries. P33 now blames a leaked process once: one boot of the
  probe failed 19 tests for one leak. (PR #253)
- **Three scheduler tests wait for the spinner they rely on to run.**
  `sched-load`, `sched-migrate` and `sched-migrate-refuses` each start a
  pinned spinner and then rely on it running. Each waited for something
  a spinner that has only been placed already satisfies: a non-zero load,
  or its worker `READY`. `tools/placed-running-probe.py` found the spinner
  not yet running at 98-99 of 100 of `sched-load`'s checks, and at 1-14
  of 100 of the others'. `sched-load`'s 0 ms failure was a read inside the
  idle CPU's switch, where the thread is dequeued before it is current.
  The spinner now says it has run (`entered`), and the tests wait for
  it. `sched-migrate-refuses`' spinner outranks the reaper and `quiesce`,
  and a rival at the reaper's priority, made runnable on its CPU before
  the migrate, must not run. (PR #255)
- **A failed test releases what it made, and a test that leaves network
  state is named once.** One `net-dns` failure used to take eight tests
  with it. It returned holding its tap and one of the eight DHCP/DNS
  service slots, `net-multiguest`'s eighth tap then failed for want of a
  slot and kept its seven, and every later tap open failed.
  `tools/net-leftover-probe.py` reproduced that exactly.
  - The expiry check now asserts that the aging reclaimed everything
    pending before it, not an empty table, which a still-draining flood
    can refill.
  - Every acquisition in the network tests registers its release with
    the runner (`selftest_defer`), and the runner runs what a test still
    holds, last first. That covers taps, services, sockets, interfaces,
    files, hooks, settings and threads (whose arguments outlive their
    join). `irq-route` releases its line and its periodic source the
    same way.
  - The runner compares interfaces, services and sockets before and
    after every test, and fails a test only for what it added: fewer is
    never a leftover.
  - Every network test was forced to fail at its last check and at its
    midpoint, in one boot each. At the last check, 50 of 50 were forced
    on x86-64 and 49 on aarch64, where one test passed fewer checks than
    counted. At the midpoint, the first run hung both architectures: two
    interfaces were registered on the stack. With those fixed, 50 of 50
    were forced on both. Each time exactly the forced tests failed and
    nothing was left behind. (PR #257)
- **`net-hostinput`'s window update is checked as a stream, and the
  zero-window probe has a test.** The check failed three times. A zero
  window with data waiting sends a one-byte probe on the retransmit
  timer, and the test's blocked phase (~180 ms) runs just under the
  200 ms RTO. On a slow host the probe went first, and the data resumed
  past it, which the check (all 50 bytes in the first segment) refused.
  `tools/zero-window-probe.py` forced it both ways. The check now asks
  for every one of the 50 bytes, in any order (`hin_recv_stream`), and
  `net-zero-window-probe` proves the probe and what follows it: an
  update that acks the probe, one that does not, and one that arrives
  before it is read. No TCP code changed. (PR #259)
- **`sched-balance-hysteresis` judges the balancer by what it saw.** It
  failed twice with "the balancer moved a thread for a difference of
  one", which the balancer cannot do: it re-checks every pull under both
  locks. The test judged pulls by sampled loads, and that failed two
  ways.
  - A third thread briefly runnable on A is a real 3 against 1, a pull
    the rule allows, and a sampler every ~8 ms can miss it.
    `tools/hysteresis-probe.py` reproduced the message that way.
  - The load hint reads a yielding CPU one high mid-switch. So the
    sampled premise broke in nearly every boot, and a balancer lowered
    to a threshold of one passed as "not asserted".

  `sched_migrate_from` now records each balancer pull's locked
  difference on the thread it moves (`bal_pulls`, `bal_gap_min`, debug
  builds). The test fails any pull below two, and a third thread
  spinning beside the pair must draw a pull, at two or more. (PR #261)
- **`smp-wake` posts to an idle target and reads what the wake
  decided.** It failed once on CI with no reschedule IPI counted. The
  test posted as soon as the waiter read `BLOCKED`, which
  `waitqueue_prepare` sets before the waiter switches out. A post in
  that window finds the waiter itself running, and `sched_wake` rightly
  sends nothing. `tools/smp-wake-probe.py` reproduced it exactly. The
  test also counted any reschedule IPI during the whole block, so it
  could pass without this wake's.
  - It now waits for the target to read idle before posting.
  - `sched_wake` records on the woken thread whether it asked for a
    reschedule, and the target's handled count before it sent
    (`wake_resched`, `wake_ipi_base`, debug builds; `ipi_count_on`).
  - The test asserts both, and repeats a round whose target turned busy.

  (PR #263)
- **`thrtest` step 25 asserts what each phase of a broadcast allows.**
  It failed once on CI, reading the mutex word as something other than 1
  after the requeue. The requeue wakes one waiter, which relocks the
  held mutex at 2, and if it gets there before the probe reads, 2 is
  correct. `tools/cond-phase-probe.py` made that order certain and
  failed the check on both architectures.
  - Before the requeue, the word must read 1.
  - After it, 1 or 2, and the run logs which.
  - A third run forces the waiter-first order and asserts 2; a forced
    wait that times out fails.
  - The unlock-first order stays the usual one, and is not guaranteed.

  (PR #265)
- **The self-test hang watchdog is armed for each test, at that test's
  budget.** An arming fires once and only an arm clears it, and the runner
  armed once for the whole run, so `cosmofs-replay` (13-20 s, no kicks)
  fired it in every debug boot and the 229 tests after it -- every network,
  guest, process and signal test, `process-user`, `syscall-fuzz` -- had no
  watchdog. `tools/watchdog-spent-probe.py` showed a 9 s sleeper after it
  went unreported on both architectures.
  - The budgets are one table in the kernel, printed as `SELFTEST:
    budgets default=8000 process-user=20000 cosmofs-replay=40000`; the
    harness judges by that line alone, and a run with tests and no line
    fails.
  - The runner arms the watchdog before each test at its budget. A
    passing boot prints no `[WATCHDOG]` dump, and the harness forbids it.
  - `watchdog-spend` leaves a quiet arming fired; `watchdog-rearm`, next,
    finds the runner re-armed it.
  - Its first catch: a `net-lo-tcp` hang with the test thread blocked on
    a socket, now in `docs/testing/flakes.md`.

  (PR #267)
- **`net-lo-tcp`'s backlog step asks which client it accepted.** It
  connected two clients to a listener, accepted once, and waited for
  `hi` on the first. But TCP queues a connection when the listener
  processes the client's final ACK, on the network worker that flow
  hashes to, after `connect()` has returned. So the second client can be
  accepted first, and the step then hung with every CPU idle: the
  per-test watchdog's first catch. `tools/accept-order-probe.py`
  reproduced it on both architectures by holding the first client's ACK.
  - The step (`lo_tcp_backlog`) matches the accepted socket's peer to a
    client, receives on that one after a bounded readable wait, and
    expects the reset on the other.
  - `net-accept-order` runs the same step in the forced order:
    `tcp_test_hold_ack` (debug builds) holds the first client's ACK in
    `tcp_input` until the second is queued.
  - `unixtest`'s backlog step says why its order holds: AF_UNIX queues
    at `connect()`.

  (PR #269)
- **A spinner sampled mid-interrupt still names the spinner.**
  `lockup-sample` starts a spinner on another CPU with interrupts on and
  asserted the sampled PC was in `spin_here`. On x86-64 the sample is an
  NMI, which can land while an ordinary interrupt runs on the spinner's
  CPU, and the leaf PC is then the handler's -- three CI sightings, all
  x86-64, all on commits that change no kernel code
  (`docs/testing/flakes.md`, the second with the interrupt tail and
  `spinner_main` at frame #6). `spin_here` now records the exact address
  it returns to in `spinner_main` (`__builtin_return_address(0)`), and the
  test accepts the spinner by that frame: the leaf in `spin_here` with
  that return just above it (uninterrupted), or the leaf elsewhere with
  that return deeper in the trace (interrupted). The `MAIN_FN_BOUND` bound
  on `trace[1]` goes; the masked (`lockup-sample-irqoff`, `lockup-hard`)
  and tick-sampled (`lockup-sample-busy`) checks keep the leaf-PC form,
  correct for them. `tools/lockup-interrupted-probe.py --force` parks a
  cross call on the spinner's CPU and samples into it: with the old check
  that forced sample fails as the sightings did, with the new one it
  passes. (PR #271)
- **A cosmofs metadata block says how it is checksummed.** Every metadata
  header carried a CRC32C with the algorithm hardcoded, while data blocks
  self-describe (`cfs_inode.csum_algo`: CRC32C or Poly1305) -- so on an
  encrypted filesystem the data was authenticated and the metadata only
  CRC'd, and a metadata block written by any other algorithm was
  indistinguishable from corruption. The header's spare word becomes
  `csum_algo`, written `CFS_CSUM_CRC32C` and covered by the block's own
  CRC. `cfs_mhdr_fault_of` resolves it before the checksum: a pre-v11
  image's zeroed word and `CFS_CSUM_CRC32C` both read as CRC32C, so no
  format version is threaded to the verify site, and any other value is
  `MHDR_ALGO` -- a distinct fault named in the metadata-fault message,
  rather than a bad checksum. `CFS_VERSION` is 11; the superblock and
  label keep CRC32C as the fixed bootstrap. Authenticating metadata is the
  enabled future work (the wrapped-key block is verified before the key is
  unwrapped, so metadata checksums cannot be authenticated unconditionally).
  `cosmofs-metadata-csum-id` proves a sealed block names CRC32C, a legacy
  block reads as CRC32C, an unsupported algorithm is `MHDR_ALGO`, and a
  one-bit corruption is `MHDR_CRC` -- the two distinct. (PR #273)
- **A timer is a submittable I/O object.** The async I/O ring drove any
  object with a readiness operation -- files, sockets, devices -- but had no
  timer to submit: its only timer was `aio_wait`'s whole-call timeout, a bare
  return, not a completion, so "wake me after T" could not be multiplexed
  with I/O and told apart from "nothing was ready". `timer_create`
  (`SYS_timer_create`) returns a timer kobject (a timerfd): armed with an
  initial delay and an optional interval, it becomes `READABLE` once it has
  expired, a `READ` returns the expiration count and resets it, and it rides
  the existing `POLL`/`READ` path with no new AIO op -- so a submitted `POLL`
  completes with the entry's `user_data` when it fires, and it serves
  `poll`/`select` and a blocking read too. `release` marks it dying so the
  callback cannot re-arm, then `timer_cancel_sync` cancels and waits out a
  callback in flight; a submitted timer is kept alive by the ring's reference
  while parked, so it cannot be freed under the ring. `aio-timer` proves a
  20 ms one-shot submitted as `POLL` completes with its `user_data` after it
  fires and not before, `READ` returns the count then `-EAGAIN`, a periodic
  timer fires repeatedly, and a create-and-close without submitting cancels
  at `close`. (PR #275)
- **A bound device can be reset in place.** The device model had
  `match`/`probe`/`remove` and no reset: the only in-place re-init of a bound
  device was a full remove+reprobe, which replaces the device and its
  higher-level object (a virtio-blk becomes a fresh `blkdev`, invalidating
  every reference). `device_reset(dev)` + a `reset` op on `struct
  device_driver` close that: the device stays bound and registered while the
  driver re-initializes the hardware. `blk_reset` pauses submissions into the
  pending queue (the `recovering` gate the timeout path uses) and drains the
  submit path, then reopens; virtio-blk's reset mirrors its remove's teardown
  (`virtio_device_reset`, `virtq_free` releasing the interrupt, then the
  in-flight slots completed `-EIO` once) and its probe's rebuild
  (`virtio_device_init`, `virtq_alloc`, `virtio_device_ready`) on the **same**
  `blkdev`, re-reading the geometry and failing on an incompatible
  capacity/block-size or queue-size change. `device-reset` proves a bound
  virtio-blk reset in place keeps the same disk registered and its data
  intact, a driver with no reset is `-EOPNOTSUPP`, and an unbound device
  `-ENODEV`. (PR #277)
- **Fault injection for a duplicated received frame.** `FI_NET_RX_DUP` joins
  the fault-injection kinds: when armed, `rx_common` delivers a second copy of
  a frame -- made before the original is queued (a worker could otherwise free
  it mid-copy) and carrying `M_CSUM_OK` -- so the stack meets the same frame
  twice, a link-layer retransmit or a switch flooding. It fires only where the
  receive runs in a thread (loopback; a thread-deferred driver), a no-op in a
  driver's interrupt handler like every kind. `net-rx-dup` doubles a loopback
  TCP stream and the sink still receives the bytes once, in order (sequence
  dedup), and doubles one ARP request through the ethernet path -- two replies,
  one cache entry. (PR #279)
- **Priority inheritance in the sleeping mutex.** A mutex owner is boosted to
  the priority of the highest-priority thread blocked on it, and up the chain
  of owners, so a medium-priority thread can no longer starve a high-priority
  one that is waiting on a lock a low-priority thread holds. `struct thread`
  gained `base_prio`; `priority` is the effective value, raised while a held
  mutex has a higher-priority waiter and restored on release. One `g_pi_lock`
  serialises donation and restoration as the outermost lock (run-queue and
  wait-queue locks nest under it), and `sched_reprioritize` requeues a
  ready/running/blocked thread, re-checking its CPU against a migration.
  `prio-inversion` stages the classic three-thread inversion on one CPU and
  shows the high thread now acquires before the medium thread finishes. (PR #281)
- **`statx(2)` for the Linux personality.** The modern stat call (x86-64 332,
  AArch64 291) joins `fstat`/`newfstatat`/`stat`/`lstat`: `lx_statx` resolves
  the dirfd+path the same way `newfstatat` does and marshals a 256-byte
  `struct statx`. `stx_mask` reports exactly the fields the kernel keeps —
  type/mode, nlink, uid/gid, inode, size, blocks, block size, mtime and ctime
  — and omits `STATX_ATIME` and `STATX_BTIME`, which `struct cosmo_stat` does
  not record, so a caller is told they are absent rather than handed a value
  the kernel never kept. `lxtest` checks the fields against `fstat` on the
  same file. (PR #283)
- **`eventfd(2)` for the Linux personality.** A `uint64` counter and a wait
  queue as a kobject on the readiness template (`kernel/io/eventfd.c`, the
  timer object is the model): a `write` adds its 8-byte value and wakes
  readers, a `read` drains the whole count to zero — or returns 1 and
  decrements in semaphore mode — and wakes writers, with the all-ones write
  rejected and an overflowing write blocked, as on Linux. Carrying
  `read`/`write`/`ready`/`poll_wq`, it serves `poll`/`select` and blocking
  read/write; readiness and reads also ride the I/O ring, though a ring write
  of an all-or-nothing counter is not spin-safe and no eventfd door onto the
  native ring exists today. `eventfd2` is wired on both arches and the
  older `eventfd` on x86-64; `EFD_SEMAPHORE`/`EFD_NONBLOCK` are honoured and
  `EFD_CLOEXEC` is a no-op under the spawn model. (PR #285)
- **`timerfd(2)` for the Linux personality.** A waitable timer fd, built by
  giving the aio-timer unit's timer kobject (`kernel/io/timerobj.c`) the
  control surface it lacked: a disarmed create, `timer_obj_settime`
  (cancel-reset-rearm, reporting the old setting), and `timer_obj_gettime`
  (remaining). `timerfd_create` takes `CLOCK_MONOTONIC`/`REALTIME`/`BOOTTIME`
  (BOOTTIME aliased to monotonic), `TFD_NONBLOCK`/`TFD_CLOEXEC`, and a
  read-only fd; `timerfd_settime` disarms only on a zero `it_value` and fires a
  past `TFD_TIMER_ABSTIME` deadline at once; `timerfd_gettime` reports the time
  remaining. The periodic re-arm, the expiration count and the resetting 8-byte
  read ride the existing timer object, which already answers `poll`/`select`.
  (PR #287)
- **`memfd_create(2)` for the Linux personality.** An anonymous memory-backed
  file: `ramfs_anon_reg` makes an unlinked `VNODE_REG` on the root ramfs mount
  (born unlinked — `VNODE_PINNED` cleared, `nlink` 0 — so the open file owns
  the only reference and the vnode and its pages are freed on the last close),
  which `memfd_create` installs read+write (`MFD_CLOEXEC` a no-op; sealing and
  hugepages rejected). `ftruncate` is wired alongside — `vfs_ftruncate` calls
  the vnode `truncate` op for any fd open for writing — so a program sizes the
  memfd and `mmap`s it; the file reads, writes and maps through the existing
  page cache. (PR #289)
- **`epoll` for the Linux personality.** The scalable readiness interface, as
  a kobject holding an interest set (`kernel/io/epoll.c`): `epoll_wait` arms a
  wait entry on every member's `poll_wq` and the set's own queue and reports
  the ready ones — the async I/O ring's multi-wait with a persistent, dynamic
  set in place of a per-call array, composing the existing readiness operations
  with no new mechanism. `epoll_create1`/`create`/`ctl`(ADD/MOD/DEL)/`wait`/
  `pwait` are wired (create and wait on x86-64; create1, ctl and pwait on
  both), level-triggered, with `EPOLLONESHOT`. A finite timeout wakes the
  waiter directly; `epoll_ctl` wakes the set so a concurrent waiter
  re-evaluates. Nesting an epoll and auto-remove-on-close are deferred
  (explicit `EPOLL_CTL_DEL`); `EPOLLET` was deferred here and landed in
  PR #301. (PR #291)
- **`sysinfo(2)` for the Linux personality.** The coarse machine snapshot, no
  longer a stub: `lx_sysinfo` fills `struct sysinfo` from the stats the kernel
  already keeps — `uptime` from the monotonic clock, `totalram`/`freeram` from
  the buddy allocator's page counts (`pmm_get_stats`, `mem_unit = 1`, bytes),
  and `procs` from the process count. Load average, swap and high memory are
  reported zero (the system has none). (PR #293)
- **`mremap(2)` for the Linux personality.** In-place resize of a whole
  anonymous mapping: `lx_mremap` validates the lengths (rejecting a size near
  `UINT64_MAX` before rounding) and calls `vm_user_remap`, which finds the
  region, checks it is a whole anonymous mapping and grows or shrinks it — all
  under one hold of the space lock, so no concurrent `munmap`/`MAP_FIXED` can
  race the resize. It extends or trims the region record itself: a grow keeps
  the region's flags (guard pages, name) and never leaves two regions, and a
  grow with no room after it is `-ENOMEM`. `MREMAP_MAYMOVE` is accepted but
  never relocates (so `realloc` falls back on its own), and
  `MREMAP_FIXED`/`MREMAP_DONTUNMAP`, file/physical mappings, and sub-range
  resizes are `-EINVAL`. (PR #295)
- **System V shared memory for the Linux personality.** `shmget`/`shmat`/
  `shmdt`/`shmctl`, backed by the memfd mechanism: a segment is an anonymous
  ramfs file (`kernel/ipc/shm.c` holds the key/id registry), and `shmat` maps
  it `MAP_SHARED` — at the kernel's choice, or at an exact page-aligned address
  (`-ENOMEM` if occupied, no silent relocation), read-only under `SHM_RDONLY`.
  The segment record is reference-counted (the registry holds one reference,
  each live attach one), so `IPC_RMID` unlinks the id and drops the registry
  reference while live attaches keep the pages until the last `shmdt` — SysV's
  "destroyed on the last detach", straight from the refcount. `shmctl`
  `IPC_STAT` reports the size and attach count; `IPC_SET`, `SHM_RND`,
  `SHM_REMAP`, `SHM_HUGETLB`, resize and IPC namespaces are deferred. (PR #297)
- **`signalfd` for the Linux personality.** `signalfd`/`signalfd4` make a
  descriptor that reads blocked signals as `signalfd_siginfo` records, so a
  program can fold `SIGCHLD`/`SIGTERM` into a `poll`/`epoll` loop — the fourth
  fd-based event source after eventfd, timerfd and epoll. It is a readiness
  kobject (`kernel/io/signalfd.c`) holding just a mask, reading the current
  process's pending signals and polling a per-process `signalfd_wqh` the signal
  path wakes; the object has no process pointer, so a passed or inherited fd
  reports the reader's signals. The signal core gained a consume-by-mask
  dequeue and now keeps a *blocked* ignored signal pending (so a `signalfd` for
  `SIGCHLD`, whose default is ignore, sees child exits). `SIGKILL`/`SIGSTOP`
  are never reportable; non-RT coalescing (one record per signal number). (PR #299)
- **Edge-triggered epoll (`EPOLLET`).** The epoll object now honours `EPOLLET`
  instead of refusing it: an edge member is reported only on a transition into
  readiness, not on every wait while it stays ready. Each registration carries
  an `armed` flag beside the one-shot `disabled`; `collect` reports an edge
  member only while armed and disarms it on report, re-arming when the member is
  drained or on a real (non-timeout) wake, and the wait's sleep decision gates
  on `armed` so a disarmed-but-readable member sleeps rather than spinning.
  Level-triggered behaviour is unchanged; an undelivered edge is re-armed, not
  lost. (PR #301)
- **Lockdep hardening: bounded diagnostics and module-safe class names.**
  The start of the lock-discipline milestone
  (`docs/audit/2026-10-03-lock-discipline-audit.md`). A long dependency
  cycle could overread the diagnostic path buffer, and lock-class names
  pointed into module memory that unload could reclaim. Returned paths are
  now bounded, class names are copied into kernel-owned storage with an
  identity that survives a module reload, the shared class-cache, IRQ-usage
  and graph accesses are atomic, panic enters console mode before reporting,
  and `LOCKDEP=0/1` overrides the build default. ASan reproduced both the
  overread and the use-after-free before the fix; 416 self-tests on both
  architectures. Report: `docs/audit/2026-10-03-lockdep-report.md`.
  (PR #302)
- **Lockdep validates IRQ dependencies, restoration and timer
  cancellation.** Transitive IRQ-safe to IRQ-unsafe dependencies are
  caught whichever of the usage label or the edge arrives last, with IRQ
  trylocks classified apart from successful IRQ-enabled thread trylocks.
  Spinlock irqrestore is checked against the state its irqsave saved, and
  cancelling a timer while holding a lock its active callback needs is
  reported, from a bounded 64-slot table of locks learned from observed
  callbacks (unobserved paths and other callback waits remain open). The
  cwd and clock tests gained UP-safe controls without weakening their
  assertions; 416 self-tests, UP and SMP, on both architectures. Plan:
  `docs/audit/2026-10-03-lockdep-context-plan.md`. (PR #303)
- **Consistent lockdep diagnostics and concurrent-reader validation.**
  Normal graph dumps print from a private consistent copy, remote CPU
  held stacks are read through bounded atomic snapshots that never wait on
  the target, and panic reports the actual thread and IRQ/preemption
  nesting instead of always naming boot. A host model drives the real
  graph and snapshot helpers under TSan (`host-test-lockdep-tsan`), real
  x86 NMIs check that a snapshot is stable under the graph lock and refused
  while the interrupted writer is busy, and a matched `LOCKDEP=0/1`
  benchmark measures warmed spin paths. Review also cut the AArch64
  initial user-stack builder frame from 5,328 to 192 bytes. 417
  self-tests. (PR #304)
- **Serialised interrupt writers and consistent thread snapshots.**
  Registration and removal of an interrupt vector take a raw per-vector
  lock, so concurrent writers can no longer race the publication record
  while dispatch stays lock-free. Lockdep counter snapshots are taken
  under the graph lock and thread mutex stacks publish through a
  single-writer sequence, so panic diagnostics print a consistent stack or
  say it is unavailable. Host tests race the real interrupt source under
  TSan, a kernel test races writers against a real IPI, and graph searches
  are measured through all 1,280 class/subclass nodes. The lockup sampler's
  response/deadline ordering race is fixed. 419 self-tests on 1 and 4
  CPUs. (PR #305)
- **Unhandled-interrupt totals and lockdep search bounds.** Both
  architectures' unhandled-interrupt warning totals are now atomic, and
  `irq-unhandled` sends repeated IPIs to unregistered vectors on every CPU
  before checking handled reuse. Host tests cover invalid dispatch,
  oversized initialisation and failed synchronous removal. Host-only
  counters bound the graph search's queue, bitmap and reconstruction work
  at full capacity (compiled out of the kernel), and `lockdep-first-bench`
  times first public acquisitions against reuse. 421 self-tests with
  lockdep on and off. (PR #306)
- **Lockdep failure paths that cannot hang.** Re-entry into the
  validator's graph raw lock by the CPU that owns it now fails stop with a
  named diagnostic instead of spinning, exercised by direct probes and
  real x86 NMIs. Fatal output skips the log ring and the VirtIO console's
  tracked locks, keeping serial and framebuffer. The contention test
  drains its lock, timer and worker before reporting a missed callback,
  and `lockdep-mutex-bench` times verified queued mutex acquisitions
  after a controlled 1 ms hold. CI exposed three test assumptions, fixed
  without weakening them: `net-nat` waits for its flood outcomes before
  aging, `irq-route` waits for five counted deliveries, and the NIC
  benchmark and chaos boots get measured budgets. 422 self-tests.
  Probes: `tools/lockdep-contention-probe.py`,
  `tools/lockdep-reentry-probe.py`. (PR #307)
- **Observed spin contention and acquisition handoff.** The contention
  self-test no longer relies on a 5 ms callback landing inside a 20 ms
  hold: a self-test-only per-CPU observer publishes actual failed spin
  exchanges, and a nested IRQ wait must restore the outer observation.
  `lockdep-spin-bench` measures plain and irqsave cross-CPU handoff after
  an observed wait and a controlled 1 ms hold. The first CI boot found a
  startup dependency -- an IRQ-masked owner waiting for a runnable waiter
  whose CPU the reaper held, waiting on that owner's TLB acknowledgment --
  fixed by having both participants rendezvous with IRQs enabled, with no
  budget changed. 423 self-tests on both architectures; no two-CPU full
  suite pass is claimed. Report:
  `docs/audit/2026-10-04-spin-contention-report.md`; probe:
  `tools/spin-contention-probe.py`. (PR #308)
- **Two-CPU validation.** Unchanged `main` failed every two-CPU boot and,
  for `sched-spread`, every three-CPU boot; all three failures were test
  defects, with no kernel change. `virtio-remove-inflight`'s `irq-order`
  pass put its nonpreemptible holder and remover on one CPU, and then a
  submitter preempted inside `blk_submit` behind the holder kept
  `blk_unregister`'s drain waiting. The removal now runs on the test thread
  with the submitter parked, and five stamps prove the overlap.
  `sched-spread`'s bound predated S29, under which the running creator's
  CPU never ties; two CPUs skip with that reason. `sched-balance-pair`'s
  2 ms poll expired on every tick before `balance_tick` on the only
  receiving CPU; it now blocks on a move signal. Full suite at one to
  four CPUs on both architectures. Report:
  `docs/audit/2026-10-05-two-cpu-validation-report.md`; probe:
  `tools/two-cpu-probe.py`; runner: `tools/two-cpu-matrix.sh`.
- **Two-CPU CI boot.** `make test-smp2` boots the debug suite with
  `QEMU_SMP=2` into its own `boot-test-smp2.log`, and CI runs it on both
  architectures beside the four-CPU boots, so a self-test that needs a
  third CPU without saying so fails in CI rather than only on a local
  two-CPU run.
- **Quiescence memory ordering.** Six litmus tests check the epoch
  protocol against the C11 model with herd7 (`make litmus`): the grace
  period race-free, unlink visibility, the release sequence through two
  waiters, onlining and the grace-period wake, each with reachability
  witnesses and negative controls that weaken one order and must flip the
  verdict. The epoch-core host model runs under TSan
  (`make host-test-quiesce-tsan`) with two new models and two
  negative builds that must report a race. Both are in CI, the litmus
  tests in a `debian:sid` job where herdtools7 is packaged. The model found
  a real hole: a grace period read the online CPUs before W1 while a CPU
  coming online published before marking itself online, so a reader on
  the new CPU could keep an unlinked object past its free (allowed under
  RC11; seen 5 times in 2,000,000 on an M1). Two `seq_cst` fences, W1b and
  Q0, close it. Report: `docs/audit/2026-10-05-quiesce-memory-order-report.md`.
- **Lockdep callback classes.** Each timer callback function is a lockdep
  pseudo-class (`LOCKDEP_KIND_CALLBACK`): a callback holds it while it
  runs, and every `timer_cancel_sync` acquires it without holding it, so the
  ordinary cycle check reports a wait that could deadlock against any
  observed callback of the function -- on another timer, through a chain,
  or with the callback arriving after the wait -- where the per-object
  profile saw only the execution in progress. No existing code reported.
  The class table grew from 320 to 384 (a debug boot had reached 307
  before; callback classes add 17). `lockdep-callback` with
  `tools/lockdep-callback-probe.py`'s two negative controls; 424 self-tests.
  Report: `docs/audit/2026-10-05-lockdep-callback-classes-report.md`.
- **Lockdep raw interrupt-state pairing.** With `LOCKDEP=1`,
  `arch_irq_save`/`arch_irq_restore` wrap the architectures'
  `_hw` operations and keep each context's outstanding saves (the
  thread's, or the CPU's before it has one). A restore is reported if
  nothing is outstanding, if it is out of order, or if interrupts were
  enabled inside the region, and a thread may not exit with a save
  outstanding. The tree had no violation. The first version ran its checks
  inline and so stopped tail-calling the hardware restore. `schedule()`'s
  preempt-at-restore recursion is bounded only by tail calls, so a one-CPU
  boot double faulted on the idle thread's stack. The checks are now out of
  line, and `check-kernel-elf.sh` fails a kernel whose restore chain is not
  tail calls. `lockdep-irq-pairing` with four negative controls;
  425 self-tests. Report: `docs/audit/2026-10-06-lockdep-irq-pairing-report.md`.
- **Scheduler restore loop.** `schedule()` ended in `arch_irq_restore`,
  whose preemption point entered `schedule()` again when a reschedule was
  pending, bounded only by every link compiling to a tail call. Now the
  pass is `schedule_pass()` and `schedule_internal()` loops while
  `preempt_point_due(s)` -- the same predicate, asked with interrupts off
  before the restore -- then restores with `arch_irq_restore_nopoint`. S31:
  `schedule()` never re-enters itself with interrupts masked, asserted in
  debug builds; `check-kernel-elf.sh` checks the structure, and its four
  per-link tail-call checks are removed with reasons. Baseline: one-CPU
  x86-64 idle chains of 47–72 reschedules; a 192-byte forced call put the
  idle thread 13.8 KB deep on its 16 KB stack. `sched-restore-loop` (3,200
  trips) with `tools/sched-restore-loop-probe.py`'s three controls; 426
  self-tests. Report: `docs/audit/2026-10-06-sched-restore-loop-report.md`.
- **Flake triage: `net-nicbench`, the sync lower bounds, the shootdown
  report.** `net-nicbench`'s UDP rate is bounded by the host's
  per-datagram `sendto` through QEMU's user-mode network -- 115 us idle on
  the macOS host, 700 us and more in a slow mode that held for ten
  consecutive boots of unchanged `main` and then lifted -- which an ARP
  round trip, answered inside QEMU, never pays; the e1000e model pays it
  synchronously in the `TDT` write, virtio-net by a full ring. The phase
  is a 500 ms window rather than 10,000 sends, prints a per-send
  histogram, the driver's share (`netif_tx_probe`), the ring's peak
  occupancy (a `tx_pending` op in both drivers), refusals, the sender's
  switches and the gateway's ARP state, and is back on the default 8 s
  budget. `irq-sync` and `timer-cancel-sync` time their `>= 10 ms` bound
  from the callback's own entry. The x86-64 TLB shootdown keeps a mask of
  acknowledgements and, at its unchanged 1 s deadline, names each silent
  CPU with its thread, IRQ/preempt state, last tick, NMI sample and held
  locks. Three probes. Report:
  `docs/audit/2026-10-06-flake-triage-report.md`.
- **Host modes.** Two unexplained per-boot modes on the macOS development
  host, tested against efficiency-core placement with a new `QEMU_WRAP`
  (a command QEMU runs through). The background policy slows every
  benchmark fourfold; the utility clamp with QEMU at nice 5 reproduces
  `net-nicbench`'s ARP-normal, UDP-slow mode in a third of its rounds
  (e1000e driver share 75 %), either alone does not; a foreground CPU load
  halves everything together. The two-mode `irqrestore-bench` readings
  are not core placement. `LOCKDEP=1` is about half of every debug
  benchmark number, which settles the September-to-October drift. Found
  on the way: the second interface's gateway sometimes stays unresolved
  and the UDP rate was of frames that never left; the warm-up now waits
  for the entry and reports `udp not measured` instead. A plan item
  records that a full transmit ring refuses a UDP send with `-ENOBUFS`
  where Linux blocks. Report: `docs/audit/2026-10-06-flake-triage-report.md`, §7.
- **Neighbour entries per interface.** The ARP table and the ND cache
  were keyed by address alone, so the second of two interfaces resolving a
  shared address found the first's entry: no request of its own, retries on
  the first interface, its packet out of the wrong interface to the wrong
  MAC. QEMU's two backends sharing a gateway MAC hid it. `find`/`nd_find`
  take the interface, `arp_lookup`/`arp_delete` name it, an interface going
  down flushes its entries as removal does (N25). `net-arp-per-interface`
  and `net-nd-per-interface` (two fake interfaces, one address, two MACs)
  fail at their first check under the old keying, restored by
  `tools/arp-per-interface-probe.py --old`. `net-nicbench` fails again on an
  unresolved gateway; no test moves the table's clock any more. Report:
  `docs/audit/2026-10-07-neighbour-per-interface-report.md`.
- **Down interfaces hold no neighbour entries, closed.** The input paths
  read `NETIF_UP` before the table lock and the resolve paths not at all,
  so a caller that lost the CPU to `netif_set_up(false)` between its
  decision and the lock learned or allocated on the down interface. Both
  tables read the flag under their lock; a resolve on a down interface is
  refused with the packet counted dropped; every writer of the flag word
  publishes with a release store. `net-neigh-down-race` parks each caller
  at the window with debug hooks while the interface goes down;
  `tools/neigh-down-race-probe.py --old <race>` restores the old order in
  one path at a time and fails at that race's own check. Report: `docs/audit/2026-10-07-neighbour-per-interface-report.md`, §8.
- **Completion waits in the lock graph, and what the suite never drives.**
  A wait holding a mutex that the completion's signaller needs was outside
  lockdep: a completion had no class. Each completion name is one now
  (`LOCKDEP_KIND_COMPLETION`, keyed through the completion's own spinlock
  class, so `struct completion` gains no field): a wait records the
  mutexes held across it, a thread-context `complete()` the mutexes held at
  the call, deferred until the thread's next event and discarded when that
  event is its own wait for the same object (the RAM block device completes
  in `submit`; USB and AHCI cancel after a timed-out wait). Interrupt and
  callback signallers record nothing: the waiter holds no spinlock and no
  spinlock reaches a mutex, so they cannot be on such a cycle. No history,
  which is where crossrelease and DEPT got their false positives. The tree
  reported no violation; the class table went 384 → 512 (a boot had reached
  382). The runner prints the timer callback functions set up and never run
  and the completion classes never signalled or never waited for: one
  callback (`delack_timer`) and one polled production class
  (`xhci-first-scan`) on this tree.
  `lockdep-completion` (four reports, five silent controls),
  `tools/lockdep-completion-probe.py` (four modes). Report:
  `docs/audit/2026-10-07-lockdep-completion-waits-report.md`.
- **Completion waits: the tidy-up.** Seven items from the completion-waits
  unit, one commit each: the report dated when the work was done; the
  blocked-signaller shape named as a limit of the model; `net-tcp-delack`,
  which found that the delayed acknowledgement could never fire (the
  receive path's output after every segment sent the owed ACK at once and
  cancelled the timer it had just armed) and the correction (`ack_now`
  against `delack_pending`) that makes it fire as the design document
  always said; the NVMe no-vector admin path waiting on its completion,
  forced by `FI_NVME_ADMIN_POLL` for `nvme-admin-poll`; the xHCI module
  init waiting for the first scan instead of polling; an interface's flag
  word read once per packet and handed down to the firewall and NAT (N26),
  with `net-netif-flags` parking a datagram between two checks while the
  flag flips and `tools/netif-flags-probe.py --old` showing the old reads
  masquerade a source the masquerade's own anti-spoof refuses; and the
  lockdep class-table peak printed against its capacity, warning at 90%.
  The coverage listing reports no timer callback never run. Report:
  `docs/audit/2026-10-07-completion-waits-tidy-up-report.md`.
- **The delayed acknowledgement against a Nagle peer.** The tidy-up made
  the delayed ACK fire for the first time; a peer with Nagle on that writes
  a request in two parts holds the second until the first is acknowledged,
  so the question was whether the change costs such a peer 40 ms a
  request. Measured: it does not, in any shape where the application
  reads, because the owed acknowledgement leaves with the read (N27),
  unconditionally -- where Linux withholds it in pingpong mode and has the
  stall itself. The harness gained a write-write-read exchange both ways
  (a port-8 service in the guest, the reverse on the back-connection, with
  and without `TCP_NODELAY`; the `NODELAY` median bounded), and the finding
  that QEMU's user-mode backend disables Nagle toward the guest, so those
  batches measure the host kernel; `net-tcp-nagle-peer` builds the Nagle
  peer on loopback and bounds the medians at half the timer against a
  reading and a busy server; `tools/delack-nagle-probe.py --old` boots
  the rule as it was before b76e4536. No TCP rule changed. Report:
  `docs/audit/2026-10-07-delack-nagle-report.md`.
- **epoll interest removal on the final close.** A descriptor closed
  without `EPOLL_CTL_DEL` kept its object alive and evaluated (epoll v1's
  one recorded deviation), so an event loop written for Linux never
  really closed a TCP socket in a set: no FIN, the connection leaked. The
  open file description is the kobject, so `struct kobject` now counts its
  handle-table slots across every process and the close that empties the
  last one removes the object's registrations from every set (items on
  the object's `watchers` list under one global watch mutex, outside
  `ep->lock`; A9). A `dup`'d or inherited descriptor keeps the
  registration; an add racing the last close is refused; a set released
  with entries unlinks them first; a waiter asleep on the member is woken
  so the release -- the FIN -- follows the close. Nesting stays refused,
  with the reason recorded (a member's events do not reach the set's
  queue). `epoll-close` (eight cases, a loopback server for the FIN),
  `LXEPOLLCLOSE` in `lxtest`, `epoll_musl` (static musl, x86-64 CI),
  `tools/epoll-close-probe.py --old` failing at the baseline. Report:
  `docs/audit/2026-10-07-epoll-close-report.md`.
- **epoll readiness by callback, and nesting.** Every `epoll_wait`
  snapshotted every member, pinned each and parked a wait entry of its
  own on each member's queue -- O(registered) per call, and the reason a
  set could not be a member of a set. `struct wait_entry` gained a
  callback kind (run by the wake under the queue's lock; removable under
  it; detached with `WAIT_CB_FREED` by a dying queue's owner, which then
  waits a grace period -- Linux's POLLFREE); every item owns one on each
  queue its member's directions wake, a wake links the item onto the
  set's ready list under a new ready-list spinlock and wakes the set's
  queue, and a wait sleeps on that queue alone and walks the ready list
  (A10). Level items are re-queued after a report, edge and one-shot items
  come back only by a wake or a MOD; the wake generation counter went. A
  set may be a member of a set: its wake forwards with a lockdep subclass
  per chain depth (`nests`), self is `-EINVAL`, a loop or a chain of more
  than four sets `-ELOOP` (A11; four is lockdep's subclass count). The
  never-registered object's last close takes no lock: a `watched` flag,
  a store-buffering pair proved by `tests/litmus/epoll/watched.litmus`.
  `epoll-scale` (1 to 1024 members, flat), `epoll-wake-race`, `epoll-nest`,
  `epoll-close-bench`, `LXEPOLLNEST`, `epoll_musl`'s nested case,
  `tools/epoll-callback-probe.py` (two `--old` modes, `--baseline`,
  `--measure`). `init --block` reads a pipe of its own, closing the
  "known `--block` flake". Module ABI 6. Report:
  `docs/audit/2026-10-07-epoll-callback-report.md`.
- **The epoll-callback follow-up: `wake_one` and the nesting limit.**
  `wake_one` had walked its queue to the end for callback entries, making
  a contended mutex unlock O(waiters) under the spinlock; callback entries
  have a list of their own and `wake_one` stops at its one thread again
  (`mutex-wake-bench`, `tools/wake-one-probe.py` on the three trees;
  module ABI 7). The nesting limit is Linux's five sets, not four:
  lockdep has a fifth subclass (800 KiB of order graph) rather than a
  capped subclass, which would report a false recursion at the fifth
  level. Report: the epoll-callback report's §7.
- **Network packet-parser fuzzing (plan §12).** The protocol layers --
  `ether.c` through `tcp.c`, `nat.c`, `fw.c` -- and the tap services compile
  unchanged on the host over `tests/fuzz/shim_net.c` (the interface
  registry with frame capture, the work queue run on demand, timers over a
  clock the target advances, a counted allocator); `tests/fuzz/netpkt.h`
  builds and checks frames. Three targets under ASan and UBSan in `make
  fuzz` and CI: `fuzz_net_frame` (Ethernet frames into the whole receive
  path on an uplink and a masquerading guest tap, with sockets, an
  established and a half-open connection; a corpus of frames from a boot's
  capture, `tools/pcap-to-seeds.py`), `fuzz_tcp_segments` (a program of
  segments and host actions into one connection, every state change
  checked against RFC 793 through `tcp_test_state_change`), `fuzz_dhcp_dns`
  (the DHCP filter and the DNS proxy through `TAPSVC_HOST_TEST` doors). The
  oracles: locks balanced, every transmitted frame well formed and
  checksummed, tables bounded, nothing leaked after teardown, the TCP
  machine. First finding: a peer's FIN acknowledging the last segment in
  flight, after the host had closed with window-held data unsent, left the
  connection in CLOSING for ever (the FIN branch of `tcp_input` built a
  bare ACK and ran no output; nothing else would); fixed, with
  `net-fin-acks-last-data` and `tools/net-fuzz-probe.py --old fin-output`.
  Not host-fuzzable and recorded: the NIC receive descriptors, the tap
  device file, `netif.c`'s worker. Report:
  `docs/audit/2026-10-07-net-fuzz-report.md`.
- **The census waits out wake references.** main's CI went red on the
  #326 merge: `net-accept-race` under the chaos migrator, every check
  passing, "left the network changed: ... sockets 0 -> 1". A worker's
  wake reference outlived the test's last put, and the runner's census
  counted it. TCP's and UDP's wake references are now counted
  (`sock_wake_ref`, `socket_wake_refs`). The census counts sockets only at
  an instant none is held, after a barrier through every worker
  (`net_workers_barrier`, factored out of `netif_unregister`). New:
  `net-census-wake-ref` (a CONFIG_DEBUG seam holds a worker past the
  test's last put) and `tools/census-wake-ref-probe.py`, whose
  `--adversary` reproduces the CI line on any tree, including #326's
  first parent. Record: `docs/testing/flakes.md`.
- **Network fuzz oracles past the receive path.** Where the net-fuzz unit's
  coverage stopped (its report's §5). `fuzz_net_frame` gains IPv6 sockets and
  a connection on the link-local address, and host-action records: UDP sends
  from eight socket shapes to sixteen destinations, a full transmit ring
  (`-ENOBUFS`), IPv6 segments, and neighbour messages. Its oracles now
  include a unicast frame's MAC matching its interface's ARP or ND entry
  (N25, `nd_lookup`). The new `fuzz_net_config` drives the firewall and NAT
  editors against a model of what was configured; fw.c's `FW_HOST_TEST`
  hook checks that every rule deciding a frame is installed at that moment.
  Fixed: `nat_pf_clear` kept its rules' translations (`net-pf-clear`); a
  tap's release purged its guest before destroying the tap, so a queued
  frame's masquerade entry outlived it into the next tap on the subnet
  (`net-tap-release-order`). Made defensive: `pcb_kill_locked` runs once.
  Coverage of the four net targets' union went from 68.2 % to 78.7 %
  (`ipv6.c` 84 %, `udp.c` 79 %, `nat.c` 80 %, `fw.c` 92 %);
  `tools/fuzz-coverage.py`. Report:
  `docs/audit/2026-10-08-net-fuzz-oracles-report.md`.
- **Wake references counted only where the census reads them.** PR #330's
  `g_wake_refs` was a machine-wide atomic touched twice per TCP/UDP socket
  wake in every build, read only by the self-test census. It now exists
  under `CONFIG_SELFTEST`; elsewhere `socket_wake_refs()` is 0 and
  `sock_wake_ref`/`sock_wake_unref` compile to the tryget and the put (a
  release build has no `g_wake_refs` symbol on either architecture). The
  ordering is unchanged where it counts. The debug seam's `wake_hold` reads
  its armed target first and takes no lock when unarmed. New:
  `tools/bench-ab.py`, two revisions' boot benchmarks booted alternately.
- **Bounded completion handling in interrupt context.** The 184 s
  `virtio-remove-inflight` hold (PR #330's CI) is reproduced and fixed.
  `bio_complete` resubmits from the block layer's pending queue, so
  `vblk_done` refilled its own device, and against a device that
  completes at once it never saw the ring empty.
  - `blk-irq-budget` reproduces it: one handler call popped 15,754
    completions and its CPU went 1,002 ms without a tick (both
    architectures and one CPU). A 12 s storm gives CI's
    `hard lockup: cpu 0 no tick for 10000 ms`.
  - New `kernel/core/irqpoll.c`: a 32-completion budget per handler
    call, the remainder on a per-CPU `irqpoll/N` worker, one consumer at
    a time. `irq_poll_disable` and `irq_poll_synchronize` are the
    deferred halves of `synchronize_irq`.
  - Used by the virtqueue core (callbacks take a budget; `virtq_free`
    disables), NVMe queues and the xHCI event ring. The audit found
    AHCI and e1000e already bounded.
  - Also new: the per-call pop count in virtio-blk (module ABI 8), a
    per-CPU maximum tick gap in self-test builds,
    `tools/irq-budget-probe.py`, and CI uploading debug kernel and module
    ELFs on failure.
  - Report: `docs/audit/2026-10-08-irq-budget-report.md`.
- **irq_poll under lockdep; module symbols; the rule-removal rule.**
  A follow-up to #334.
  - Every call of a driver's `poll` (handler and `irqpoll/N` worker) runs
    inside a lockdep callback class named by its function; a virtqueue
    names it by the driver's callback (`irq_poll_set_class`).
    `irq_poll_disable` and `irq_poll_synchronize` acquire the class unheld
    and then `might_sleep`. They sleep on the irq_poll's idle queue instead
    of yielding. The worker runs `poll` with preemption off. No report on
    the current tree; an audit found every lock under the six polls taken
    with irqsave.
  - A backlog keeps the worker at the highest priority for one 10 ms slice
    (`IRQ_POLL_HOLD_NS`), then time-slices at the default until it ends.
    Unbounded, a refilled queue livelocked `virtio-remove-inflight` (the
    test thread READY behind `irqpoll/0`; 36 s on two CPUs, 240 s timeout
    under chaos). `blk-irq-budget` now requires a default-priority
    bystander on every CPU to run within 250 ms during the storm (998 ms
    before, 14 ms after).
    A lowered worker is raised again by a timer after another slice, so a
    busier thread above the default cannot hold it off either
    (`irqpoll-boost`: 24 ms gap, 290 ms without the timer).
  - Review (Qodo): the idle queue is woken under the irq_poll's lock (a
    waiter could return and free it mid-wake); a callback class entered in
    thread context lives on the thread's held stack, so an interrupt nested
    over the worker's poll is no false recursion (case 5, probe mode
    `cpu-stack`).
  - `lockdep-irqpoll` self-test and `tools/lockdep-irqpoll-probe.py`
    (`no-wait`, `no-class`, `no-worker-class`, both architectures).
  - Lockdep: a report made after the checker is already off (another CPU's
    cascade of the first) is dropped, and the irqsave/irqrestore hooks
    return while off. AArch64 had printed two bogus reports interleaved
    with the real one.
  - The loader prints `module: base <name> text ... size ...`. The boot
    harness lays out each `.ko`'s text group as the loader does and
    resolves module frames to function and line (`vblk_done [virtio_blk]`),
    shown on the stalled CPU of a forced storm on both architectures.
    `tests/boot/test_module_symbols.py`.
  - Network invariant N28: removing a rule ends the state that copies it
    (a DNAT translation, reaped with its forward), not the state that only
    records admitted traffic (a firewall flow). `fuzz_net_config` holds
    flows and masquerade entries unchanged across rule, policy and forward
    operations.
  - Found and recorded, not fixed: virtio-net's remove drains before its
    poll stops.
  - Report: `docs/audit/2026-10-08-irqpoll-lockdep-report.md`.
- **Device lifecycle Unit 1: virtio-net removal (PR #336).**
  - Two deterministic debug tests prove main's missing DMA unmaps and
    reset-time RX refill on x86-64 and AArch64: held completions left
    34 maps with zero unmaps, 31 outstanding buffers unreclaimed and
    `rx_posted == 32`; a reset-time callback posted another RX buffer.
    GONE already rejected the late frame; no protocol delivery was proved.
  - Private RX/TX ownership tables survive queue-cookie destruction.
    Removal excludes senders, stops both polls before reset, synchronizes
    vectors/frees queues, then unmaps and returns every remaining buffer.
    Partial probe rollback uses the same cleanup. Invariant V11 records
    the teardown contract; shared module/syscall interfaces are unchanged.
    Qodo review revision `71322638` replaces TX scans with a private
    free list and record cookies. Exhaustion, failed-publication rollback,
    reverse completion and reuse are checked before both removal cases.
  - `vnet-remove-pending`, `vnet-remove-late` and
    `tools/vnet-remove-probe.py --old` (strictly only the two target
    failures). The ledger is private to the synthetic device and absent
    from release; unarmed hooks use a plain load without a lock or RMW.
  - Full local matrix passes on both architectures, including CPUs 1/2/4,
    SMP2, chaos, retry, host tests/fuzz/analysis/reproducibility, expected
    crash and release boots. Release kernel/module symbol checks pass.
    Fresh analysis retains 27 x86-64 / 28 AArch64 existing diagnostics
    outside the changed driver/fixture; target success is not warning-free.
    The full matrix was repeated after `71322638`; branch CI run
    `37835499625` passed both architectures and memory-order litmus.
  - Source audit of the other eight drivers' remove/reset/rollback paths
    is in the report. Unproven stop failures, late publication, callback
    retirement and pre-registration RX cases are in inventory §8.
  - Report: `docs/audit/2026-10-08-vnet-remove-report.md`.

- **Static analyzer gate (2026-10-09; PR review pending).**
  - Every analysis refreshes structured reports and rejects unexpected
    diagnostics using stable keys and reasoned architecture baselines.
    Original inventories: 27 x86-64 / 28 AArch64; eight remain on each.
  - Separate fixes remove the proven or trivially removable findings.
    Deterministic runtime probes additionally prove RAM fixture setup and
    NVMe worker-start cleanup leaks, repaired in separate commits.
  - Old/fixed gate and cleanup probes pass on both architectures. The full
    local matrix passes, including crash and reproducibility checks;
    branch CI and merge CI are pending.
  - Report: `docs/audit/2026-10-09-analyzer-gate-report.md`.

- **Device lifecycle Unit 2: fault and interleaving sweep (2026-10-09; PR #338).**
  - Proven, fixed, and probed on x86-64 and AArch64: NVMe submit across
    controller death (dead rechecked under the queue lock), virtio-rng
    repost after reset, and unacknowledged stops -- NVMe disable, AHCI
    port stop and COMRESET, e1000e RX/TX disable, xHCI Stop Endpoint,
    Disable Slot and halt. Each fixed path keeps DMA until the device
    acknowledges.
  - xHCI cancel contract (U14): Stop Endpoint -> Disable Slot -> halt;
    a request is returned only after an acknowledgement, else quarantined
    and `usb_cancel` returns `-EIO` (U10). `usb_sync_msg` bounces through
    an HCD-owned block; usb-storage, usb-hid and the hub keep request
    memory and bios on `-EIO`. The hub worker waits for `remove` to
    release its request.
  - Refuted with deterministic tests: AHCI probe rollback IRQ ordering,
    active network worker removal, xHCI cancel against a running callback.
  - net-nicbench eth1 failure: not an inherited ARP entry (the rebound
    netif reuses the address, but the flush ordering holds, N25); a
    leftover net-hostinput connection resolved the gateway during the
    ARP phase and the benchmark's hook ate the reply. The benchmark now
    resolves the gateway first.
  - Report: `docs/audit/2026-10-09-device-lifecycle-unit2-report.md`.

- **Roadmap M1: sound randomness (2026-10-09; PRs #339, #340).**
  - PR #339 adopted the [1.0 roadmap](../roadmap-1.0.md) and the scope
    rules in `AGENTS.md`.
  - The pool separates an input pool from the output key; inputs reach
    the key only through a reseed of at least 256 credited bits (S16),
    the first of which seeds the pool. Per-request ratchet for forward
    secrecy; reseed at most every 60 s after seeding.
  - Sources behind `arch/rng.h`: RDSEED (32 bits per read), RDRAND (4),
    RNDRRS (32), RNDR (4), each credited only on CF=1 / NZCV=0000 (S17);
    virtio-rng credited 4 bits per byte.
  - `random_ready`, `random_wait_ready`, `random_boot_wait` (up to 5 s
    before the self-tests and init, one WARN); Linux `getrandom` flags;
    cosmofs refuses an encrypted format or key load unseeded with
    `-EAGAIN` after 5 s (S18). Every caller classified in
    `docs/kernel/security/design.md` §6.
  - `make test-entropy` (CI): no-entropy boot and CPU-only boot on both
    architectures.
  - Report: `docs/audit/2026-10-09-m1-randomness-report.md`.

- **Roadmap M2: persistent system (2026-10-10; PRs #342, #343, #344).**
  - GPT partitions as block devices (`kernel/block/gpt.c`, `part.c`):
    both copies of the table must be valid and agree; partitions named by
    entry number (`vda1`, `nvme0n1p1`), bios bounded by the partition's
    capacity (D16), removed before their disk (D17).
  - Boot protocol v7: `\cosmo\cmdline` and the GUID of the partition the
    loader was read from. The boot image is a GPT disk with the ESP as
    partition 1 and a one-sector command-line slot.
  - Filesystem registration and the root mount moved from `vfs_init` to
    boot composition (`kernel/core/bootfs.c`); `root=PARTUUID=` and
    `root=<device>` resolved after the boot partition scan; sysctls
    `kernel.cmdline`, `kernel.root`, `kernel.rootdev`.
  - Report: `docs/audit/2026-10-10-m2-persistent-system-report.md`.
  - PR 2 (#343): `/dev/blkctl` (raw sectors, rescan, format), native
    `COSMO_AT_RANDOM`, `/sbin/cosmo-install`; two 16 KiB on-stack arrays
    removed (`format_at`'s members, `lz4_compress`'s table -- the latter
    reachable on main from any `fsync` of a compressible file, proved by
    `tools/lz4-stack-probe.py`).
  - PR 3 (#344): `SYS_switch_root` and `vfs_switch_root` (V37), `/dev` and
    anonymous files off the live root, init's disk root, `/bin/sync`,
    `make test-install` (install, reboot, persist, fallback) in CI.
    M2 ticked.

- **Roadmap M3: real process model (2026-10-10).**
  - PR 1 (#345): personality lifecycle and initial-stack hooks (`claims_elf`,
    `init`, `release`, `platform`, `auxv`, `fork`, `exec`;
    `kernel/syscall/personality.c`), so `process.c` names no personality;
    `-Wframe-larger-than=2048` with 33 exemptions listed in
    `scripts/frame-baseline.txt` and checked at the kernel link;
    `vm_space_fork` and the copy-on-write fault (memory design §8,
    M48-M50), proved by the `vm-fork` self-test.
  - PR 2 (#346): `process_fork` (P35) with spawn's steps shared; Linux `fork`,
    `vfork` and fork-like `clone` (L16); vfork borrows a reference-counted
    space (`vm_space_share`/`vm_space_put`, M51); FP/SIMD registers,
    handles, dispositions and mask inherited; SysV shm attach records
    copied; `MAP_SHARED|MAP_ANONYMOUS` backed by an unnamed file; `lxtest`'s
    fork section.
  - PR 5 (#349): TCP sender silly-window avoidance (RFC 1122 4.2.3.4, N29):
    `net-bench`'s 1 MiB/s mode on slow CI boots was the stream falling into
    300-byte segments, nothing lost; `net-tcp-sws`,
    `tools/tcp-sws-probe.py`. Report:
    `docs/audit/2026-10-11-tcp-sws-report.md`.
  - PR 3 (#347): exec in place (`process_exec_images`, `process_execve`; P36) at
    both doors (Linux `execve`, native `SYS_exec` 103), `#!` scripts,
    close-on-exec handles (L17), personality switching on exec, vfork
    released at exec; `image_build` shared with spawn; `lxtest`'s exec
    section and usertest's native exec checks.
  - PR 4: static musl BusyBox 1.37.0 built from pinned sources (musl
    1.2.5, compiler-rt 19.1.7 builtins) with the project's clang on both
    architectures (`ports/busybox/`); `/bin/busybox` and 48 applet links
    (symbolic-link entries in the boot archive), native programs that
    collide renamed `cosmo-<name>`, the installed system's console BusyBox
    ash (`/etc/console-shell`); `chmod`/`fchmodat`/`utimensat`,
    `vfs_setattr`, a per-process umask, `/dev/null` and `/dev/zero`; fixed:
    `nanosleep`'s remainder, `mkdir` of `.`, arm64 open-flag numbers, a
    fork child's AArch64 thread pointer (PR 2); `make test-busybox` and CI
    job `busybox`. M3 ticked.
  - Report: `docs/audit/2026-10-10-m3-process-model-report.md`.

- **Boot harness: firmware-stall retry (2026-10-11; PR #364).** A blocker
  for M4: `tests/boot/firmware_stall.py` gives every harness boot
  (`run_boot_test.py`, `install_test.Boot`) one retry when OVMF shows no
  loader banner within 30 s, reported as "firmware stall, retried"; a
  second stall fails, and any output of ours ends the watch.
  `tests/boot/test_firmware_stall.py`. Report:
  `docs/audit/2026-10-11-firmware-stall-retry-report.md`.

- **ceesafec 0.95.132** (2026-12-28, `ceesafec-132`): the pin moves from
  0.95.69 to the latest release, which the desktop's CeeUI needs. No source
  changed. TinyCC, the system's C compiler, passes `-Wl,--gc-sections` over,
  with which the new compiler links, and has the two functions of
  `<immintrin.h>` that its runtime uses on x86-64: without them no CeeSafe
  program could be built on CosmoOS (`tools/tcc-ceesafec-probe.py`).
  `docs/audit/2026-12-28-ceesafec-0.95.132-report.md`.
- **`net-bench` counters and fixed windows (2026-10-11; PR #363).** A
  blocker for M4: #351 sent aarch64 CI's `net-bench` over its 8 s budget
  and was reverted (#356). `net-bench` now prints, per round, wall time,
  RTO fires and backoff, fast retransmits, retransmits, RTO wait time and
  netrx/loopback drops (TCP counters `CONFIG_SELFTEST` only); with #351
  re-applied on CI the slow rounds had none of them, so the test was
  restated as 300 ms windows with per-flow integrity checks
  (`docs/testing/flakes.md`). Report:
  `docs/audit/2026-10-11-net-bench-restate-report.md`.

- **Roadmap M4: interactive and networked (2026-10-11).**
  - PR 1 (#351, reverted by #356 when aarch64 CI's `net-bench` went
    over its budget; re-landed after `net-bench` was restated, #363):
    `scripts/fetch-pinned.py` takes an ordered URL list per archive
    (upstream, then this repository's `pinned-sources` release), three
    attempts each with backoff, an error naming every URL (a busybox.net DNS
    failure had turned main red, run 38105614715). The kernel's DHCP client
    (`kernel-services/network/dhcp.c`, N30): every NIC interface
    (`NETIF_AUTOCONF`) without a fw_cfg address runs DISCOVER/OFFER/
    REQUEST/ACK, renews at T1, rebinds at T2, loses the address at the
    lease's end; the boot waits up to 10 s for the leases. netctl version 7
    lists the leases; `netcfg` writes `/etc/resolv.conf` from them
    (`/etc/rc`). BusyBox gains `wget`, `nslookup`, `stty`, `tty`.
    `net-dhcp-client`, the client in `fuzz_dhcp_dns`, `make test-net-login`
    (acceptance a-c) and CI job `net-login`.
  - PR 2 (#352): pseudo-terminals (`/dev/ptmx`, `/dev/pts/N` on a ramfs at
    `/dev/pts`; the slave a `struct tty` with the console's line
    discipline; hangup on the master's close), a terminal registry (one
    controlling terminal per session, T17), `TIOCSCTTY`/`TIOCNOTTY`/
    `TIOCGSID`/`TIOCSWINSZ` (SIGWINCH)/`TIOCGPTN`/`TIOCSPTLCK` and the rest
    of what musl and a shell ask, `OPOST` and `TOSTOP` (SIGTTOU, T20),
    `COSMO_SPAWN_SETSID` for init's console shell (ash job control on the
    console), `/proc/<pid>/fd`, switch_root carrying nested mounts;
    `tty-pty`, `lxpty`, test-net-login's console stage.
  - PR 3 (#366): static dropbear 2026.94 from pinned source on both architectures
    (`ports/dropbear/`: public-key login only, password authentication
    compiled out, no login records, Ed25519 host key made at the installed
    system's first boot from the seeded pool and kept); `cosmo-install`
    writes `/etc/passwd`, `/etc/group`, `/root/.ssh/authorized_keys` and the
    `dropbear` service; `test-net-login` gains acceptance d (ssh key login,
    `ssh -tt` with a pty, window size and job control) and e (the host key
    survives a reboot). M4 ticked.
  - Report: `docs/audit/2026-10-11-m4-interactive-networked-report.md`.

- **`threads_settle` names what it saw (2026-10-12; PR #367).** Main's
  merge run for #365 failed `sched-restore-loop`'s machine-wide thread
  count settle once (aarch64, no-entropy boot; rerun passed). No allowance
  added: `threads_settle` (schedtest.c) now prints the count it saw and
  dumps the thread list when it gives up, so a next sighting says whether
  a thread came (named in the dump) or went (a count below the expected).
  Record: `docs/testing/flakes.md`, "`sched-restore-loop`: the thread
  count not back in 200 ms".

- **Roadmap M5, security baseline (2026-10-12; in progress).**
  - PR 1: verified boot. `make image` signs `\cosmo\manifest` (SHA-512 and
    size of `kernel.elf`, `boot.tar`, `cmdline`; Ed25519 in the module
    trailer, `scripts/mkmanifest.py`); the loader checks it with the
    kernel's own `sha512.c`/`ed25519.c`/`keyring.c` and ring, each file
    before it is used, and refuses naming the file; boot protocol v8
    (`verify_flags`, `verify_key_id`); banner, `boot:` log line and sysctl
    `kernel.verified_boot`; `VERIFY_BOOT=0` builds a loader that checks
    nothing and the kernel says UNVERIFIED BOOT. The signed command line
    says `root=boot-disk` (the CosmoOS root partition on the loader's
    disk), so `cosmo-install` copies the ESP byte for byte and signs
    nothing. `make test-security` (acceptance a-b), its own CI job.
  - PR 2: user-space ASLR for both personalities, drawn from the pool at
    every spawn and exec (`image_build`): stack top (22 bits of pages),
    initial stack offset (8 bits of 16 bytes), mmap base (28 bits;
    `space->mmap_base`, kept across fork), `ET_DYN` bias (28 bits), Linux
    break (13 bits); the interpreter now goes at the mmap base. Debug
    builds walk every new image for W+X or an executable stack
    (`vm_user_wx_violations`). `test-security` stage `aslr`: static musl,
    static-PIE musl and native probes, ten runs each (acceptance c).
  - PR 3: operation-specific privileges. `struct credentials.privs`, six
    `PRIV_*` bits; `cred_privileged` deleted and its thirty sites each
    name their privilege (table in the report); init starts with all,
    fork/spawn/exec inherit, `COSMO_SPAWN_DROPPRIV` drops, leaving uid 0
    drops all, nothing adds; raw devices carry `open_priv`;
    `SYS_sysctl_set` (`kernel.hostname`); `/proc/<pid>/status` `privs:`;
    `/sbin/priv`; svc `privileges` key, dropbear `net cred`.
    `test-security` stage `priv` (acceptance d), test-net-login checks
    the ssh session's set (e). M5 ticked.
  - Report: `docs/audit/2026-10-12-m5-security-baseline-report.md`.
- **Roadmap M6, release (2026-10-12).**
  - PR 1: `native_signal_frame` is one generic function over
    `arch_sigframe_place`/`arch_sigframe_enter`/`arch_sigreturn_frame`
    (`kernel/arch/<arch>/user.c`); the WXN crash test calls
    `arch_mmu_sync_icache_kernel`. The 32 stack-frame exemptions of
    `scripts/frame-baseline.txt` are gone (path buffers and the fsck
    report on the heap, the AArch64 Linux signal frame written in pieces,
    NVMe PRPs straight into the slot, self-test buffers static); a new
    exemption needs its measured depth and reason. Debug boots paint
    thread stacks and fail on one over 75 % (S32; 49 % x86-64, 52 %
    AArch64 deepest). `process_spawn` no longer leaks namespaces on a bad
    cwd; GICC "online capable" is bit 3. `cosmo-install` copies the
    repository to `/var/lib/pkg/repo`; `test-install` installs `hello`
    after reboot.
  - PR 2: CI runs in the project's toolchain image (`ci/Dockerfile`,
    bases pinned by digest), built and pushed to
    `ghcr.io/vkuttyp/cosmoos-ci` only when it changes and pulled by
    digest; `make release` makes the signed release set with
    `SHA256SUMS`, and `make reproducible` compares it.
  - PR 3: the five-file docs for ACPI, kernel objects, system calls and
    cosmofs completed from the code (invariant sets AC, OB, SC, CF), and
    `architecture.md` for the usb, e1000e and ahci drivers;
    `scripts/check-docs.py` (CI job `docs`) requires all five files in
    every subsystem directory `docs/README.md` lists.
  - PR 4: the user guide (`docs/guide/`, seven pages) with every command
    run by `tests/guide/run_guide.py` in CI (Linux both architectures;
    macOS on main); README status, "Not in 1.0", the plan's post-1.0
    preface, inventory lines closed by M1-M6 struck.
  - PR 5: the release workflow (two builds per architecture from the
    tag in fresh containers, compared; M1-M5's acceptance tests and the
    guide on the published bytes; notes with the toolchain digests, the
    third-party digests and the release key; a GitHub release), the
    release key `release-2026` (id `36ae7bb4947896ab`), the
    `v1.0.0-rc1` dry run green first time, M6 ticked, `v1.0.0`.
  - Report: `docs/audit/2026-10-12-m6-release-report.md`.
- **After 1.0: AArch64 platform discovery (2026-10-13, v1.0.1).** Boot
  protocol v9: the loader finds the serial console in the SPCR, else the
  DBG2, records it and writes there after ExitBootServices; the kernel's
  early console is that port or none (then the framebuffer from the first
  line; `serial=none` forces it), input polled when no interrupt is named.
  QEMU virt's fixed addresses are used only when the RSDP's OEM is QEMU's;
  the PSCI conduit comes from the FADT; the GTDT is read at the right
  offsets. Found on Parallels: `arch_mmu_map` lacked an ISB (4 of 6 boots
  panicked), a 64-bit BAR with a read-only upper half was sized 16 EiB.
  The platform line; `make test-platforms` (six QEMU variants, CI job
  `platforms`); the guide's "Tested platforms". Parallels reaches the live
  shell; disks, network and randomness there are the next unit.
  Report: `docs/audit/2026-10-13-acpi-discovery-report.md`.
- **After 1.0: Parallels devices (2026-10-13, v1.0.2).** Boot protocol
  v10: the loader takes a seed from `EFI_RNG_PROTOCOL` and the time from
  `GetTime`; the kernel absorbs the seed (credited half; QEMU's OVMF and
  AAVMF offer it over the virtio-rng, so ordinary boots seed from the
  firmware) and sets the wall clock from the time when there is no RTC. A
  timing-jitter source of last resort (the owner's decision, reversing
  M1's): SP 800-90B most-common-value and lag-prediction estimates,
  repetition count test, at most 1/8 bit per sample; `test-entropy` is
  one boot per source (the jitter one on AArch64 only: x86-64's TCG
  timings are sometimes wholly predictable, and refused). NVMe runs with one vector (one MSI-X entry
  or plain MSI); a legacy-only virtio device gets the legacy transport
  (BAR0 in memory, or I/O space on x86-64 through `pci_io_*`), virtio-net
  takes `MRG_RXBUF` there for the 12-byte header, and a legacy transmit's
  used length is ignored. On Parallels Desktop 27 the image installs to
  NVMe (the live image attached as NVMe too: SATA is not on PCI), boots
  the installed system, seeds in milliseconds, has DHCP, DNS, `wget` and
  ssh. Review found the histogram estimate alone would credit a cycle.
  The PR's CI found mutex starvation (`sched-migrate-stress`: a releaser
  that re-locks before the woken waiter runs wins for ever): a waiter
  overtaken once is now handed the mutex at the next unlock (S33,
  `mutex-handoff`, module ABI 10).
  Report: `docs/audit/2026-10-13-parallels-devices-report.md`.
- **After 1.0: a readable screen console (2026-10-13, v1.0.2).** A new
  8x16 face (`tools/mkfont.py`, console proportions) replaces the 5x7
  dot-matrix glyphs in 8x8 cells, one-to-one up to 1920x1080 (Parallels'
  1024x768: 128x48) and scaled above it; a scroll moves a quarter of the
  screen, and 32-bit pixels are written as rows. The loader sets the display mode
  the EDID prefers when the firmware offers it (Parallels' firmware offers
  only 1024x768 and no EDID: a virtio-gpu driver is the next unit).
  `fb-console` checks the scaled pixels.
- **After 1.0: RSA login keys and wall-clock file times (2026-10-13,
  v1.0.2).** Found by the owner over ssh on Parallels Desktop. dropbear
  takes RSA user keys (`DROPBEAR_RSA`, `rsa-sha2-256` signatures only), so an
  existing `~/.ssh/id_rsa.pub` logs in; the host key stays Ed25519, and
  `test-net-login` logs in with a 3072-bit RSA key too. `vfs_now_ns` is the
  wall clock: every new file had been dated 1970 plus the uptime. `lxtest`
  checks a new file's mtime against `CLOCK_REALTIME`, and
  `tools/file-times-probe.py --old` fails that check on both architectures.
  Report: `docs/audit/2026-10-13-console-ssh-times-report.md`.
- **After 1.0: everyday commands (2026-10-14, v1.0.2).** BusyBox `vi`,
  `less`, `top`, `free`, `df`, `du`, `uptime`, `whoami`, `clear`,
  `md5sum`, `dd`, `cmp` and `hexdump`, over what they read on Linux: procfs
  gains a fixed list of Linux system files (`meminfo`, `stat`, `loadavg`,
  `uptime`, `mounts`; P4) and `<pid>/stat`, `<pid>/cmdline`; `statfs`
  and `fstatfs`; load averages sampled on CPU 0's tick, also in
  `sysinfo`. cosmo-sh expands `$?` per pipeline. The first boot's lockdep
  panic: `/proc/mounts` read the mount table under a vnode lock; a leaf
  `g_mount_list_lock` now guards what it reads (V7). VSZ and RSS read 0.
  Report: `docs/audit/2026-10-14-everyday-commands-report.md`.
- **After 1.0: ping (2026-10-14).** BusyBox `ping` opens only a
  raw ICMP socket and parses the IPv4 header, so the kernel has raw ICMP
  sockets over IPv4 (`PRIV_NET`): every ICMP message the stack accepted
  is copied to them with its header, before the stack acts on it (N31).
  The Linux door's `socket` now reads its protocol (a ping socket used to
  become a UDP one; `tools/sock-proto-probe.py`). On Parallels the first
  build got one reply and stopped: `ping` sends each later echo from
  `SIGALRM`, and `setitimer`, `getitimer` and `alarm` were `ENOSYS`, so
  `ITIMER_REAL` came with it. `net-raw-icmp`; the networking guide pings
  QEMU's gateway three times.
  Report: `docs/audit/2026-10-14-ping-report.md`.
- **After 1.0: scp and sftp (2026-10-14).** dropbear's `scp` is built
  beside the server (`/bin/scp`), and a new pinned port builds OpenSSH
  portable 10.6p1's `sftp-server` alone (`/usr/libexec/sftp-server`), so
  `scp -O`, the SFTP-based `scp` of current OpenSSH, and `sftp` all work.
  Two things the first build found: the boot archive put `usr/` entries
  under `/boot` (they keep their path now), and `sftp-server` refuses to
  run without `prctl(PR_SET_DUMPABLE)`, which the Linux door now has.
  `test-net-login` copies 256 KiB each way in both protocols and runs an
  `sftp` batch; the ssh guide page does both.
  The unit's guide test found a scheduler corruption on main, older than
  it: a thread queued twice under sftp traffic. Two causes, each with a
  self-test and a probe: a multi-queue wait's later `waitqueue_prepare`
  wrote BLOCKED over a READY thread (S34, `wait-multi-prepare`), and
  `io_poll` returned while its timeout's callback still ran on another
  CPU, writing into the dead frame (`poll-timer-outlives`); a stress of
  sftp sessions went from a panic at round 4 to none in 800 rounds.
  Report: `docs/audit/2026-10-14-scp-sftp-report.md`.
- **After 1.0: HTTPS for wget (2026-10-14).** `wget` fetches `https://`
  URLs with the server's certificate checked. A new pinned port builds
  mbedTLS 3.6.7 and `ssl_client` on it (`/bin/ssl_client`), which requires
  the chain to end in curl's pinned copy of Mozilla's CA list
  (`/etc/ssl/certs/ca-certificates.crt`, or `SSL_CERT_FILE`), the URL's
  host name, and validity at the wall clock; entropy is `getrandom`, since
  there is no `/dev/urandom`. The BusyBox port's first patch makes `wget`
  exec it rather than BusyBox's own TLS, which checks nothing.
  `test-net-login` serves HTTPS with test certificates: a good one passes,
  and an untrusted, an expired and a wrongly named one are refused with
  the reason; `https://example.com/` works against the bundle. The PR's
  CI found `netif_rxq_count` counting every interface's queued packets
  against its own header (`net-netif-lifetime` failed under traffic); it
  counts one interface's now (`netif-rxq-count`,
  `tools/netif-rxq-count-probe.py`).
  Report: `docs/audit/2026-10-14-https-report.md`.
- **After 1.0: virtio-gpu (2026-10-14).** A 2D `virtio_gpu` module gives
  the screen console the size the display asks for: a resource of the
  scanout's size in 4 MiB `dma_alloc` chunks that `vm_map_direct_ranges`
  maps as one frame, fbcon moved onto it (`fbcon_attach`; the sink records
  the drawn rows, a thread flushes them every 16 ms, a polled flush in
  panic mode), and a new frame when Parallels resizes the scanout with its
  window (1024x768 to 1407x768 and back on Parallels Desktop). Parallels
  answered 0x1205 until the backing entries went in a descriptor of their
  own, as Linux sends them; the first attach copied the console sink's
  list link and silenced the serial console there. `make test-display`
  reads QEMU's screendump back as text with the kernel's own face, alone
  and behind the firmware's framebuffer, and the crash-test panic on
  x86-64; fbcon's drawing loops are aligned to 512 (they were inside a
  page by placement only).
  Report: `docs/audit/2026-10-14-virtio-gpu-report.md`.
- **After 1.0: the AArch64 whole-boot timeout is 300 s (2026-10-15).**
  `BOOT_TIMEOUT` per architecture: 300 s on AArch64, 240 s on x86-64. Over
  the last 40 CI runs the AArch64 entropy job's 146 boots had a median of
  212 s, its passing ones at most 235.7 s, and six timed out at 240 s with
  every self-test passed, all the no-entropy boot, which its self-test time
  puts at 240-246 s; the runners are of two speeds (about 150 s or 210 s a
  boot). `test-chaos` keeps 240 s (at most 217.9 s), and the boot probes
  under `tools/` pass the per-architecture value. The record is
  `docs/testing/flakes.md`'s entry for the 240 s budget.
- **After 1.0: AArch64 power-off (2026-10-15, roadmap-1.1 P1).** When the
  emulator exit returns, `kernel_shutdown` calls `arch_power_off`: PSCI
  `SYSTEM_OFF` through the FADT's conduit on AArch64 (none yet on x86-64,
  where ACPI S5 needs AML). The semihosting HLT is in the exception table
  and an EL1 undefined instruction is offered the fixup first, so a QEMU
  without semihosting no longer panics at the end of the boot (A27).
  BusyBox `poweroff` sends init SIGUSR2, and init syncs and exits from the
  handler. `make test-platforms` boots twice without semihosting
  (`psci-exit`, `psci-poweroff`) and requires QEMU to exit by itself; on
  Parallels Desktop 27.0.3 both commands stopped the VM in 1.1 s.
  Report: `docs/audit/2026-10-15-aarch64-poweroff-report.md`.
- **After 1.0: network inspection (2026-10-15, roadmap-1.1 S1).** The
  stack gains five listings (`netif_list`, `ipv4_route_list`, `arp_list`,
  `tcp_list`, `udp_list`), each a copy under its table's lock, and every
  view is rendered from them (N32): `/proc/net`'s `dev`, `route`, `arp`,
  `tcp`, `tcp6`, `udp`, `udp6` and `if_inet6` in Linux's layouts; the
  Linux personality's interface ioctls (`SIOCGIFCONF` and the `SIOCGIF*`
  getters; `SIOCSIFFLAGS`, `SIOCSIFADDR`, `SIOCSIFNETMASK` and
  `SIOCSIFBRDADDR` under `PRIV_NET`, the MTU and MAC setters taking only
  the current value); and netctl version 8's interface, route and
  neighbour sections, which the new native `/sbin/ip` prints in
  iproute2's format (BusyBox's `ip` is netlink-only). The DHCP client
  keeps option 12; `netcfg` writes it to `/etc/hostname` and `/etc/rc`
  applies that file at boot; `sethostname` is in the Linux personality.
  BusyBox `ifconfig`, `route`, `netstat`, `arp` and `hostname` are on.
  `test-net-login`'s stage g runs all of them on the installed system.
  Report: `docs/audit/2026-10-15-network-inspection-report.md`.
- **After 1.0: everyday applets (2026-10-15, roadmap-1.1 S2).** BusyBox
  gains 33 applets: `more`, `nl`, `od`, `strings`, `rev`, `tac`, `yes`,
  `cal`, `time`, `timeout`, `watch`, `nohup`, `killall`, `pgrep`, `pkill`,
  `pidof`, `install`, `realpath`, `split`, `fold`, `paste`, `comm`,
  `cksum`, `base64`, `unzip`, `bzip2`, `bunzip2`, `xz` (decompress only),
  `unxz`, `zcat`, `mktemp`, `logger` and `setsid`. A native `syslogd`
  service binds `/dev/log` and copies what `logger` and `syslog(3)` send
  into the kernel's log, unprivileged and so under its rate limit. The
  console shell's `HOME` is `/root` (init makes it on the live image), so
  ash keeps `/root/.ash_history`. `test-busybox` runs every new applet with
  known input and output, finds and ends a background `sleep` with `pgrep`,
  `pidof`, `pkill` and `killall`, reads a tagged `logger` line back from
  `dmesg`, and checks that one ash's command is recalled by the next; two
  `tar` testsuite cases excluded for want of `bunzip2` now pass and are no
  longer excluded.
  Report: `docs/audit/2026-10-15-everyday-applets-report.md`.
- **After 1.0: the crash test's lockdep owner (2026-10-16).** Main went
  red at #393's merge: `test-display`'s panic-lockdep boot showed
  "lockdep: graph raw lock re-entry on CPU 1" instead of its own panic.
  The `CRASH_TEST=3` seam faked lockdep's raw lock as held by the next
  CPU, a running one, which entered lockdep from an interrupt before the
  panic stopped it. The word now names CPU `CONFIG_MAX_CPUS`, which no CPU
  is; the seam makes the race certain and observed (a thread pinned to the
  next CPU takes a tracked lock after the hold every run, and the panic
  waits until lockdep's raw lock has seen it waiting, naming it in the
  line check e requires), with interrupts off on the panicking CPU from the
  hold on. `tools/crash-lockdep-owner-probe.py --old` shows the old word
  failing under that race on both architectures.
  Report: `docs/audit/2026-10-16-crash-lockdep-owner-report.md`.
- **After 1.0: process tools on /proc (2026-10-16, roadmap-1.1 S3, with
  P2).** BusyBox's `ps` and `kill` join the applets, ahead of the native
  `/sbin/ps` and `/sbin/kill` in `PATH`. `/proc/<pid>/stat` gains the
  space's vsize and rss, the controlling terminal (Linux's numbers) and
  its foreground group; `status` is Linux's `Key:\tvalue` format with
  `VmSize`, `VmRSS` and the real, effective and saved ids, then this
  kernel's privileges, domain and counts. New: `/proc/<pid>/environ` and
  the `cwd`, `root` and `exe` links, under Linux's ptrace read check
  (procfs P5: the process, `PRIV_PROC`, or the same ids while dumpable),
  read from an exec record the kernel keeps per exec (envp and the
  executable's traversed name) rather than from the process's memory;
  `/proc/version` and `/proc/cpuinfo`, after P4 was revised to admit the
  files the shell's users read by name. The sizes are read under
  `p->lock`, which exit and exec now hold to change `p->space` (P38).
  `test-busybox` checks `ps`, `top -bn1`, `free` against `sysctl`, `kill
  -l` and the new files; `test-net-login`'s stage h finds init, dropbear
  and the shell in `ps` on the installed system; the `proc-exit-read`
  self-test reads 64 exits from another CPU, and `lxtest` refuses a
  non-dumpable process's environment to its own user.
  Report: `docs/audit/2026-10-16-process-tools-report.md`.
- **After 1.0: ownership (2026-10-16, roadmap-1.1 S4).** The Linux
  personality gains `chown`, `lchown` (x86-64), `fchown`, `fchownat` and
  `chroot`; BusyBox gains `chown`, `chgrp` and `su`. `vfs_chown` is
  Linux's rule: a new owner needs `PRIV_SYS_ADMIN`, the owner may choose
  among its own groups, and a change clears a regular file's set-id bits.
  cosmofs links gain `setattr`, and `inode_sync` keeps a link a link, so
  `chown -h` persists. `chroot` needs `PRIV_MOUNT` and moves the working
  directory to the new root (Linux leaves it outside, the classic escape);
  the root is now changed under the process lock and read only through
  `vfs_current_root` (P39). `test-busybox` runs `chown`, `chgrp`, `chown
  -h` and `su` (to root, to another uid, refused without `cred`);
  `test-net-login` reads a file's and a link's owners back after the
  reboot; `lxtest` exercises `fchown`, `fchownat` and `chroot`.
  Report: `docs/audit/2026-10-16-ownership-report.md`.
- **After 1.0: power and clock (2026-10-16, roadmap-1.1 S5, absorbing
  P5).** `kernel_reboot` restarts, halts or powers off the machine: PSCI
  `SYSTEM_RESET` on AArch64; on x86-64 the FADT reset register, then
  0xCF9, the keyboard controller and a triple fault. The Linux `reboot(2)`
  and a native `SYS_reboot` reach it under `PRIV_SYS_ADMIN`, and init
  restarts on SIGTERM and halts on SIGUSR1 (BusyBox `reboot`, `halt`),
  which only a holder of `PRIV_SYS_ADMIN` may send it (security S20).
  `settimeofday` and `clock_settime` set the wall clock; `/dev/rtc0`
  reads and writes the RTC (CMOS, PL031) for `hwclock`; BusyBox `ntpd -q`
  steps the clock. Restarting with CPUs parked found that the halt IPI
  was never EOId, which hung QEMU's AArch64 firmware after the reset.
  `test-net-login` stage j restarts the installed system inside one QEMU
  (`QEMU_REBOOT=1`) and checks the RTC's time after it, `ntpd -q` against
  the harness a day ahead, and the refusals; `test-busybox` and `lxtest`
  check the rest. Report: `docs/audit/2026-10-16-power-clock-report.md`.
- **After 1.0: mounting (2026-10-17, roadmap-1.1 S6).** The Linux
  personality's `mount(2)` and `umount2(2)` share the native calls' body
  (`syscall_mount`, `syscall_umount`) under `PRIV_MOUNT`: `/dev/NAME`
  names a block device, `MS_RDONLY` is the one flag. BusyBox `mount` and
  `umount`; `/etc/rc` runs `mount -a` over `/etc/fstab`. Native `lsblk`,
  `blkid` and `mkfs.cosmofs` read and format through `/dev/blkctl`, whose
  `FORMAT` now carries a label into two of cosmofs's reserved superblock
  words (no version change); the installer names the root `cosmo-root`.
  `test-net-login` stage k mounts a blank disk from `/etc/fstab` across
  the reboot and checks `lsblk` and `blkid`; `test-busybox` and `lxtest`
  check the hand mounts, flags and refusals. The review found that one
  block device could be mounted twice; a mount now claims its device
  until the filesystem is done with it (vfs V38,
  `tools/mount-claim-probe.py`). Report:
  `docs/audit/2026-10-17-mounting-report.md`.
- **After 1.0: updating an installed system (2026-10-17, roadmap-1.1
  S7).** `cosmo-upgrade DIR` checks a release set against
  `/etc/pkg/keys`, including the loader, which `boot.tar` now carries as
  `efi/<loader>`. It replaces the ESP's boot set through its own FAT32
  writer over `/dev/blkctl`, by one-sector switches of directory entries:
  `\EFI\BOOT`'s loader first, then `\cosmo`, where the set and the loader
  it came with move together and `\cosmo\prev` keeps the previous pair. It
  then brings the root's `bin/`, `sbin/`, `usr/` and `etc/` (configuration
  someone changed is kept, with `FILE.new` beside it) and the package
  repository from the old archive to the new one. `--rollback` switches
  back, set or loader first, whichever order keeps both states bootable.
  Before writing it checks that the loader the firmware will start trusts
  both sets' keys (review, PR #399), and one run holds a lock. A pending
  marker makes a rerun finish an interrupted run. The
  release set gains `cosmoos-ARCH-cosmo-upgrade`. `make test-upgrade` (CI
  job `upgrade`) starts from the published v1.0.3, refuses untrusted and
  tampered sets and one whose loader does not trust v1.0.3's key with the
  ESP unchanged, interrupts two upgrades and boots each state, upgrades,
  rolls back (a package `pkg upgrade` changed stays) and forward again. Its first runs found a cosmofs
  defect older than S7: a compressed record whose rewrite no longer
  compressed was left unreadable (about one 12 MB `wget` in twenty);
  `record_write` now drops the record first
  (`tools/cosmofs-record-fallback-probe.py`). Report:
  `docs/audit/2026-10-17-upgrade-report.md`.
- **Before v1.0.4: cosmofs write ordering and a verified upgrade from
  v1.0.3 (2026-10-17, outside the roadmap: correctness blockers).** A
  failed `set_extent` no longer leaves the old data mapped under the new
  data's checksum: `data_write_block` and `record_write` keep the entries
  they replace and put them back (cosmofs CF16; `cosmofs-extent-fail`,
  driven by two new fault kinds; `tools/cosmofs-extent-fail-probe.py`). A
  scrub of every other write path for "a value stored before the
  operation it describes succeeded" fixed nine more sites, most by
  abandoning the transaction (`inode_sync`, `extents_store`, a dropped
  record rewritten partway, the checker's orphan repair, a commit failing
  after its deadlist fill), some by undoing (create, symlink, the bitmap
  reservation) (CF17). Releases sign `SHA256SUMS` (`SHA256SUMS.sig`, the
  `COSMOSIG` trailer alone), `cosmo-upgrade` and `fetch-release.py` check
  it before using a file, `cosmo-verify FILE SUMS SIG` is in the image, and
  the first upgrade from v1.0.3 runs a `cosmo-upgrade` that v1.0.3's own
  `pkg install -n` has checked against the release key, from the signed
  `cosmoos-ARCH-cosmo-upgrade.cpk`. `test-upgrade` gains those refusals
  and a boot that refuses a second run and a rollback neither loader
  allows. Report: `docs/audit/2026-10-17-cosmofs-ordering-report.md`.
- **The crash test's lockdep waiter (2026-10-17, main red at `d4bf1e79`).**
  `test-display`'s check e failed when a wait on lockdep's raw lock from
  before the crash test's hold was reported as the race, naming the
  panicking CPU. Only a wait on the held word is recorded now, and the
  seam makes the stale wait certain every run
  (`tools/crash3-waiter-probe.py`). Report:
  `docs/audit/2026-10-17-crash3-waiter-report.md`.

- **Boot with any amount of RAM (2026-10-18, the owner's task after
  v1.0.4).** The loader mapped a fixed 4 GiB while firmware loads it
  above 4 GiB on a 4 GiB machine, so AArch64 lost its own PC at the
  table switch: Parallels' default 4 GB VM hung after the loader's last
  line on v1.0.0-v1.0.4 (QEMU under hvf too; TCG does not show it). The
  loader now sizes the direct map to all RAM, its own image and stack,
  the ACPI tables, the framebuffer and the console, and stops with a
  message when it cannot; no protocol change. With the kernel running on
  4 GiB, a blkdev with no hardware was held to a 32-bit DMA mask and
  `blk-submit-unregister` hung. `make test-platforms` boots 1, 4 and 8
  GiB on both architectures (`tools/direct-map-probe.py`). Report:
  `docs/audit/2026-10-18-direct-map-report.md`.
- **The release version string (2026-10-18, the owner's task after
  v1.0.4).** v1.0.4's kernel said `v1.0.3-123-g1ec37307`: the release
  checkout leaves the pushed annotated tag lightweight and `git describe`
  skips it. `scripts/release-tag.sh` restores the tag and requires
  describe to name it; `scripts/check-release-version.py` stops a release
  whose kernel, file set, package or notes say anything else
  (`tools/release-version-probe.py`). Dry run `v1.0.5-rc1`, run
  39108809189, published with the right string. Report:
  `docs/audit/2026-10-18-release-version-report.md`.
- **A network package repository (roadmap 1.1 P6, 2026-10-18; #407,
  #408, #409 and the PR ticking it).** `pkg` and `cosmo-upgrade` fetch
  over HTTPS through `/bin/cosmo-fetch`, a program on `ssl_client`'s
  certificate checks (the native libc has neither a resolver nor TLS),
  with an optional key pin, same-origin redirects only and range resumes.
  A network `INDEX` carries `serial`, `published` and `expires`, checked
  before any package line (PK10). `cosmo-upgrade --fetch TAG|URL` fetches a
  release set, its signed `SHA256SUMS` first; `--check` reads the release
  index. The release workflow publishes both on GitHub Pages
  (`https://vkuttyp.github.io/CosmoOS/`) and re-signs weekly; installed
  systems name it in `repos.conf`, and every build's `/etc/pkg/keys` now
  holds the release key. `make test-pkg-net` on both architectures, the
  real published repository last. Report:
  `docs/audit/2026-10-18-pkg-net-report.md`.
- **The repository's expiry and an installed /tmp (2026-10-19, the
  owner's blocker before P3).** PK10's bound is 90 days. The publisher
  signs one serial twice, `INDEX.90` for 90 days (read first by `pkg` from
  v1.0.7) and `INDEX` for 30 (v1.0.6's `pkg`, which refuses longer, and
  the fallback after an HTTP error), so v1.0.6 systems need no action;
  every release and pre-release signs again, and the release checklist
  dispatches the job after a quiet month (GitHub disables a schedule
  after 60 days). An expired index is refused with one sentence naming
  its expiry and serial. init mounts an installed system's `/tmp` with
  the new `COSMO_MOUNT_SCRATCH`, a ramfs root of 01777
  (`tools/tmp-mode-probe.py`); the publisher always runs from `main`. Report:
  `docs/audit/2026-10-19-index-expiry-report.md`.
- **The Parallels-test residue (roadmap 1.1 P3, 2026-10-19).** A read of
  a regular file or `/dev/zero` larger than the 64 KiB bounce is filled
  (`kobject_io_type.read_filled`, one read under the position's lock), so `dd bs=1M` copies whole records.
  `wget` refusing a certificate ends on `ssl_client`'s reason, not a
  stale errno. cosmofs compares the superblock's free count with the
  bitmap before the free-log replay, so a clean mount no longer warns.
  `sftp`'s `?` link count is OpenSSH's own rendering, recorded with the
  owner's amended acceptance. `tools/p3-residue-probe.py`. Report:
  `docs/audit/2026-10-19-p3-residue-report.md`.
- **Shared libraries (roadmap 1.1 P4, 2026-10-19).** musl is built
  shared too: `/lib/libc.so`, also the dynamic linker as
  `/lib/ld-musl-<arch>.so.1`, every dynamic program's `PT_INTERP`; the
  stand-in interpreter is gone. The Linux vector gains a correct
  `AT_SECURE`, `AT_HWCAP` and `AT_HWCAP2` and room for 32 pairs; `stat`
  reports the mount as the device; W^X refusals name text relocations.
  `/bin/busybox.dyn` (applets under `/usr/bin`) passes M3's scripted test
  and BusyBox's testsuite, and `dltest` (`dlopen`, `RUNPATH`,
  `AT_SECURE`, ASLR) passes, on both architectures. `pkg` records the
  libraries a package provides and requires and refuses an install or a
  removal that would break one. Native programs stay static in 1.1.
  Report: `docs/audit/2026-10-19-shared-libraries-report.md`.
- **writev is one write (2026-10-20).** Main turned red on #416's merge:
  a kernel log line landed inside a console line, because the Linux
  personality's `writev` made one write per iovec and musl flushes a
  line as two. `lx_writev` gathers the vector into the syscall bounce and
  writes it in one call, as Linux does; a datagram socket now gets one
  datagram (lxtest), `tools/writev-probe.py`. Report:
  `docs/audit/2026-10-20-writev-report.md`.
- **The crash boots' timeout (2026-10-20).** AArch64 `test-crash` and
  `test-wxn` run the whole debug suite before their deliberate panic and
  had the runner's 180 s; main's crash boot reached 179.4 s and two
  branch boots timed out with every self-test passed. They take
  `CRASH_TIMEOUT`, 240 s on AArch64 (180 s on x86-64), from 40 CI runs'
  distribution (`docs/testing/flakes.md`).
- **Snapshots and rollback from the shell (roadmap 1.2 B1, 2026-10-20, PRs #421-#423).**
  cosmofs format 12, raised lazily by a pool's first snapshot: every
  snapshot has a uuid made unique by checking the list, ids are never
  handed out twice (the list head's `max_id`), and `cosmo-upgrade`
  refuses a set whose kernel cannot mount the root's format.
  `cosmo-snap create|list|delete|diff|rollback|clone` over `/dev/fsctl`
  version 3; `list` shows what each snapshot refers to and holds alone.
  A rollback writes a pending record and a safety snapshot in one
  transaction; the next mount makes the target the live tree in its
  first transaction and holds the safety snapshot until `init` reports
  the boot complete (CF19). A clone is a writable tree that starts as
  its snapshot; its frees are tested against its origin's tree, so
  deleting it frees exactly its own blocks (CF20). The checker names a
  bad record, a hold on a missing snapshot and a broken identity, and
  repairs each. `make test-snapshot` (CI's install job, both
  architectures) snapshots the root, breaks the system, rolls back,
  reboots, kills QEMU at three points of a rollback, and writes and
  deletes a clone. Report: `docs/audit/2026-10-20-b1-snapshots-report.md`.
- **A foreground job has the terminal at its spawn (2026-10-20).** Main
  turned red on #420's merge (documentation only): BusyBox's history
  step started an interactive `sh` from `cosmo-sh` and it stopped itself
  with `SIGTTIN`, because `cosmo-sh` spawned the job and only then made
  its group the foreground, and the job asked first. A second sighting
  (AArch64, 2026-10-18) had not been recorded. `COSMO_SPAWN_FOREGROUND`
  hands the terminal over before the child's first instruction when the
  caller is the foreground (T21); `cosmo-sh` uses it for a foreground
  job's last stage. `spawn-foreground`, `tools/spawn-foreground-probe.py`.
  Report: `docs/audit/2026-10-20-spawn-foreground-report.md`.
- **sched-restore-loop's seam spent a trap's resumption (2026-10-21).**
  Main turned red on #425's merge: `sched-restore-loop` one trip short
  (3199 of 3200), its fifth sighting. A tick between the test's arming
  and its yield preempted it from the trap's return, with interrupts off;
  the seam spent an armed resumption there, where the restore loop takes
  none. The seam now spends only on a resumption whose restore has
  interrupts on, and the test forces the trap-path preemption once every
  boot and asserts it spent none. `tools/sched-restore-trap-probe.py`.
  Report: `docs/audit/2026-10-21-restore-trap-report.md`.
- **A write-back that fails partway keeps the map it wrote (2026-10-21).**
  Found by B4's `test-pkgtx` on a full root: a record whose fifth block
  found no room had mapped the four before it in the open inode, which
  `cfs_writepages` stored only after a write that succeeded, so a file
  released before the retry left those blocks leaked (and, for a
  rewrite, freed the ones the committed inode still named).
  `sync_after_write` stores the inode either way (CF17).
  `cosmofs-extent-fail`'s `evict` case, `tools/cosmofs-partial-write-probe.py`.
  Report: `docs/audit/2026-10-21-partial-write-report.md`.
- **Boot environments and package transactions (roadmap 1.2 B4,
  2026-10-20 to 21, PRs #425 and #426, with #427 and #428).** `pkg install`,
  `remove` and `upgrade` take a root snapshot `pkg-tx-<time>` before
  changing anything, record it in `/var/db/pkg/tx-active`, and delete it
  on success; init rolls a recorded leftover back before any service and
  reboots once, with a loop guard (PK11). `pkg rollback NAME` reinstalls
  the previous version from `/var/cache/pkg/kept`, which keeps the last
  two (PK12). A transaction raises a format-11 root to 12 only when every
  boot set kept on the ESP reads 12. `cosmo-upgrade` takes the root's
  snapshot `be-<release>` before an upgrade's first write and pairs it
  with the set it ran on in `\cosmo\be` (text; the loader never reads it),
  switched with the set in one sector (from v1.0.8 on: none for a set
  whose `cosmo-upgrade` predates them); `--rollback` writes the intent,
  then the root's pending rollback (B1) with the tree it keeps paired,
  then the set, and reboots, so packages, `/etc` and the base system
  return byte for byte, and init copies the files
  the replaced tree added under `/root`, `/home` and `/var/log` to
  `/var/lib/cosmo/rollback/<snapshot>/`, keeping the hold until every one
  is. A crash after each step boots,
  and `--repair` restores the intent's pairing (U13). `--list`,
  `--prune`, `--status`. `test-pkgtx` and `be_test.py`, both in
  `test-upgrade`. Report: `docs/audit/2026-10-20-b4-boot-environments-report.md`.
- **The release kernel named another release (2026-10-21).** v1.0.8's
  first tag (`d7688f55`) failed the release workflow (run 39553838688)
  in all four builds: the cosmofs format-12 message said "(v1.0.7 and
  older)", a second describe-shaped string beside the build id, which
  `check-release-version.py` refuses; main's CI never ran that check.
  The message says "CosmoOS 1.0.7", and CI runs `check-release-version.py
  --kernel` on every release kernel against the build's own id.
  `tools/release-describe-probe.py`. Report:
  `docs/audit/2026-10-21-release-describe-report.md`.
- **The root's record was trusted (2026-10-21, PR #430).** v1.0.8 refused
  every upgrade after `--rollback` to v1.0.7 and v1.0.7's own `--rollback`
  forward again: v1.0.7's base pass left `/var/lib/cosmo-upgrade/root-set`
  naming v1.0.7's set, and `--repair` (no intent) did nothing. What the
  root holds is now told from its files outside `/etc` against each kept
  set's `boot.tar`; the upgrade refuses only when they are
  `\cosmo\prev`'s, and the upgrade, an environment rollback and `--repair`
  correct the record (`--list` names both). The record gains `release`
  and `from` lines after the set; `cosmo-install` writes it. `test-be`'s
  `forward` stage starts from the published v1.0.7.
  `tools/root-set-probe.py`. Report:
  `docs/audit/2026-10-21-root-set-report.md`.
- **The console held interrupts off for a whole write (2026-10-21, PR
  #431).** PR #429's CI run 39568825512 panicked in `entropy boots
  (x86_64)`: CPU 2 ran `dmesg` without a tick for 1223 ms and missed CPU
  0's TLB shootdown. `dmesg`'s one 32 KiB write reached `console_write`
  whole, which held `g_console_lock` with interrupts off while fbcon drew
  all of it. `console_write` now takes the lock once a line, at most
  `CONSOLE_HOLD_MAX` (256) bytes; the self-test `console-lines`,
  `tools/console-lines-probe.py`. With it, PKG-9: `pkg` says a version
  change to an older version is a downgrade. Report:
  `docs/audit/2026-10-21-console-hold-report.md`.
- **fsck and scrub as commands (2026-10-22, roadmap 1.2 B2; PRs #433 and
  #434).** `fsck.cosmofs [--check|--repair] DEVICE` runs the
  kernel's checker on an unmounted device through `/dev/fsctl`
  `CHECK_DEV` (a mount no namespace sees; read-only for `--check`, a
  commit only after a repair); init checks the root before mounting it
  (`fsck=`): bookkeeping repaired unattended, orphans and link counts
  logged, anything else refused by name to the live shell. `fsctl scrub
  [--repair]` reports unless asked to repair (`SCRUB_EX`), reads every
  tree, and is bounded by `fs.scrub_rate`; `mkfs.cosmofs --mirror`. The
  defects first (#433): a read-only mount wrote its replay (CFS-1), new
  files were records below format 6 (CFS-2), an allocation abandoned the
  transaction (CFS-6), the scrub's -EIO lost its counts (CFS-11), a
  non-directory root panicked, the scrub checked blocks the transaction
  held in memory; `tools/b2-defects-probe.py`. `make test-fsck` damages
  the installed root 23 ways (`tools/cosmofs-damage.py`). Report:
  `docs/audit/2026-10-22-b2-fsck-report.md`.
- **The guide's fetch by hostname (2026-10-22, backlog TEST-19; PR
  #438).** `example.com` answered 503 to two CI runs on 2026-10-22,
  failing main's run and v1.0.10's release run. The guide's must-pass
  fetch is now the project's own `releases/LATEST` on GitHub Pages;
  `example.com` is an `optional` console block, warned per command;
  any command answered with a 5xx is typed again up to three times.
  `tests/host/test_run_guide.py`, `tools/guide-fetch-probe.py`. Report:
  `docs/audit/2026-10-22-test19-guide-report.md`.
- **Mirror replacement and resilvering (2026-10-23, roadmap 1.2 B3; PRs
  #439, #440, #441 and #442).**
  - **#439, copy states:** a mirrored member's copies are `ONLINE`,
    `MISSING`, `OFFLINE`, `FAULTED` or `RESILVERING`. Each commit records
    them in a v13 `COPYSTATE` block, with what a copy missed: its
    `since` generation and a bitmap of regions. A pulled disk turns its
    I/O into -EIO, with no panic; the console says so once, and
    `/proc/mounts` shows `rw,degraded`. A mount holds its pool's other
    devices (CFS-5).
  - **#440, the resilver:** a `cfs-resilver` thread copies, at
    `fs.resilver_rate`, resumes from a recorded cursor, and lets writes
    reach the copy it is rebuilding. `cosmo-pool` does status, offline,
    online, replace, attach, detach and add-/remove-spare, and a spare
    takes over by itself.
  - **#441, hotplug:** PCIe native hotplug on q35 and virt (DRV-6). The
    port interrupts are MSI-X, set up after the IOMMU. VT-d bridge
    scopes now cover the buses below a bridge, and the SMMUv3 stream
    table has 4096 entries. A hot-added disk's partitions are read
    (BLK-5).
  - **#442, the acceptance test:** `cosmo-install DEVICE --mirror
    DEVICE2` and `make test-mirror`. Its first runs found two defects in
    #439's held devices: a mirrored root's boot check refused itself
    (`vfs_bdev_mounted_except`), and a pulled disk's name held the new
    disk that took it. `tools/b3-mirror-probe.py` proves both, and
    `tools/hotplug-iommu-probe.py` proves the hotplug PR's three
    IOMMU-side defects.
  - Report: `docs/audit/2026-10-23-b3-mirror-report.md`.
- **Services after a reboot, every mirror disk's ESP, the rc's final notes
  (2026-10-23, backlog USR-8, PKG-11, BUILD-7; PR #446).** The blockers
  for v1.0.12.
  - **USR-8:** init mounts a fresh ramfs on `/run` at every boot. A pid
    file records its process's start time, and `svc` takes it only if
    that process is `svc --supervise <name>` with that start time. `svc
    stop` signals a child only if it is the live supervisor's or has the
    recorded start time (U14). `tools/usr8-probe.py`.
  - **PKG-11:** an upgrade, `--fetch`, `--rollback` or `--repair`
    writes the booted ESP to the ESP of each other copy of a mirrored
    root, and reads it back. An absent copy is named. `cosmo-upgrade
    --esp-check`, run by init at every boot, names a lagging ESP and
    the repair command (U15). test-mirror's `esp` stage.
  - **BUILD-7:** an rc's release run also builds and checks the final
    tag's notes. `tools/build7-probe.py`.
  - Report: `docs/audit/2026-10-23-v1012-blockers-report.md`.
- **An encrypted root (2026-10-24, roadmap 1.2 B5; PRs #447, #448).**
  Direction B's last unit.
  - **#447, format 14:** a random master key in eight slots (Argon2id or
    a key file, sealed with ChaCha20-Poly1305, the slot's place as
    associated data); a key table the kernel holds while a writable
    mount does and wipes after; `/dev/fsctl`'s `KEY_*` and `/dev/blkctl`
    `FORMAT_KEYED`. Every header, superblock and label of an encrypted
    pool carries a 64-bit BLAKE2b tag keyed from the master key instead
    of CRC32C (CFS-7). A two-level checksum index lifts the file limit
    to 125 GiB encrypted (CFS-10). CFS-31, a member table whose seal was
    never checked, found and fixed (`tools/cfs31-probe.py`). Codex found
    a double release on a failed copy and a scrub that missed a copy its
    own read repaired; both fixed with tests.
  - **#448, user space:** `cosmo-key` (list, unlock, add, change,
    remove, bench), init's unlock before the root's check (three wrong
    passphrases restart), `cosmo-install --encrypt [--key-file]`, one
    key for a mirror. `make test-encrypt` on both architectures, which
    then runs B1-B4's tests on an encrypted root. CFS-32 (a compressed
    file stops at about 128 MiB) found by it, in the backlog.
  - Report: `docs/audit/2026-10-24-b5-encrypted-root-report.md`.
- **Dirty pages bounded, and ENOSPC at the write (2026-10-25, backlog
  MEM-9; PR #455).** The third of v1.0.14's PRs.
  - **The bound (V40):** dirty pages of reclaimable mounts are counted
    machine-wide and held under an eighth of RAM. A writer at the bound
    writes its own file back, then sleeps on `pagecache-dirty` holding no
    lock (at most fifty 100 ms sleeps), throttled before the open file's
    lock is taken; the sleep is a lockdep completion class.
  - **An AIO `PWRITE`** (found in review) asks about the bound every
    64 KiB and lets the open file's lock go to be throttled
    (`aio-pwrite-dirty`, `tools/mem9-aio-probe.py`).
  - **ENOSPC at the write (CF34):** cosmofs charges each dirty page of a
    regular file against the free blocks above the reserve, and the VFS
    commits once before the writer is told. Write-back may take the
    reserve's upper half, for the metadata a transaction takes after a
    page's charge (the first matrix lost two pages to it).
  - `make test-fill` (512 MiB with no `sync` on a 256 MiB guest; a 256 MiB
    root filled to `ENOSPC` with no page lost) on both architectures in
    CI; `pagecache-dirty-writer` failing on main; `tools/mem9-probe.py`.
    The matrix's four slow boots were another project's builds on the
    host (flakes.md).
  - Report: `docs/audit/2026-10-25-mem9-report.md`.
- **Load and unload in cycles (2026-10-26, roadmap 1.2 N1, requested by
  Nova; PR #457).**
  - **`module_cycle` (M27, debug builds only):** one module image loaded
    and unloaded `count` times through the real loader; the module
    count, kmalloc's live objects and large pages, the VM's regions and
    anonymous pages after the first cycle and after the last (each read
    once quiet) must be equal, every load
    and unload 0. Lockdep's class count is reported, not judged
    (LOCK-10).
  - `module.cycle=<archive entry>:<count>[:<hold ms>]` on the command
    line runs it at boot, after the boot modules and the DHCP wait, and
    counts a failure
    into the boot's verdict: the door for Nova's C8 module, with the
    loader still unexported.
  - The self-test `module-cycle` (200 cycles; a leak while live and an
    object kept past `shutdown` must fail it) and `make test-modcycle`
    (1,000 cycles of `cosmotest` at boot), in CI on both architectures.
  - Backlog MOD-1 and LOCK-10, from Nova's report; MOD-2 (per-module
    accounting), from the review.
  - Report: `docs/audit/2026-10-26-n1-module-cycle-report.md`.
- **CPU time and the CPU-time timers, in Nova (2026-10-27, roadmap 1.2
  A5's first PR, LX-14; PR #461).**
  - **Nova sources in tree:** `kernel/block/gpt.nova` and
    `kernel/process/cputime.nova` sit beside the C they generate, which
    stays checked in; `make nova` regenerates it with the pinned novac
    (0.1.1) and CI's "Nova sources" job fails on a mismatch
    (`docs/build/design.md`, "Nova sources").
  - **The split:** the tick samples the interrupted thread as user or
    system time, and a report divides the exact run time in that
    proportion, never below an earlier report. `ITIMER_VIRTUAL`
    (`SIGVTALRM`) and `ITIMER_PROF` (`SIGPROF`) run on those clocks;
    the arithmetic and the timers are Nova's (`cputime.nova`), the tick's
    hook and the rest C (`cpu_account.c`).
  - **Two defects fixed:** `CLOCK_PROCESS_CPUTIME_ID` and
    `CLOCK_THREAD_CPUTIME_ID` read the monotonic clock, and a process
    lost an exited thread's CPU time (`tools/cputime-probe.py --old`).
  - Linux `getrusage`, `times` and `wait4`'s `rusage`; `/proc/<pid>/stat`'s
    `utime`, `stime`, `cutime` and `cstime`. Tests: lxtest's CPU-time block
    (failing first), `test_cputime`, `fuzz_cputime`.
  - Report: `docs/audit/2026-10-27-a5-cputime-report.md`.
- **Four test and CI defects (2026-10-27, roadmap 1.2's first unit, "Always,
  whichever direction", its first PR).**
  - TEST-1: `wait-multi-prepare` judges a run only when its CPU's scheduler
    made no pick meanwhile (`sched_pick_count`, `CONFIG_SELFTEST`), since a
    re-pick of the running thread sets it RUNNING without a switch.
  - TEST-2: `module-unload-busy` judges the unload's wait on the deadline
    clock it was made with, not the per-CPU clock.
  - TEST-3: the ARP and ND park hooks are armed for one interface, so
    another interface's traffic no longer takes the test's park.
  - TEST-5: `test-display`'s failure upload leaves out the QMP sockets that
    made it upload nothing.
  - Each self-test defect has a control that fails on every boot without
    its fix (`tools/always-tests-probe.py --old`, both architectures).
  - Report: `docs/audit/2026-10-27-always-tests-report.md`.
- **LX-1 and PKG-1 (2026-10-27, roadmap 1.2's first unit, its second PR).**
  - LX-1: `signal-stop`'s child exits only once its parent has seen the
    continue; the kernel's order (an exited child reports its exit, as
    POSIX and Linux do) is unchanged and pinned by `signal-stop-exit`.
  - PKG-1: every whole-database walk in `pkg` reads every installed record
    (`installed_all`), and `upgrade` plans as many requests as packages;
    `rc.test` lists 130 hand-made records.
  - `tools/always-correctness-probe.py --old`: check 9 and 128 of 130 on
    both architectures.
  - Report: `docs/audit/2026-10-27-always-correctness-report.md`.
- **NET-6 and SEC-4 (2026-10-27, roadmap 1.2's first unit, its third PR).**
  - NET-6: the SYN-cookie secret, drawn at `tcp_init`, is drawn again by
    the first cookie made or checked after the pool seeds
    (`cookie_secret`); `net-syncookie-seeded`.
  - SEC-4: no Linux signal trampoline at a fixed address. x86-64 maps none
    (a frame needs `SA_RESTORER`); AArch64's is at a random page of the mmap
    range, drawn per exec.
  - `tools/always-security-probe.py --old`: both defects on both
    architectures.
  - Report: `docs/audit/2026-10-27-always-security-report.md`.
- **The stack protector (2026-10-27, roadmap 1.2's first unit, its fourth
  and last PR; BUILD-1).**
  - The kernel and modules build with `-fstack-protector-strong`; the
    canary is per thread, kept in the per-CPU block (`%gs:24`;
    `[SP_EL0 + 24]`) and switched with the thread; `__stack_chk_fail`
    panics.
  - x86-64's kernel compiles for `x86_64-unknown-linux-gnu`
    (`KERNEL_CC_TARGET`), the only kind of target for which LLVM honours the
    `%gs` guard; AArch64's kernel points `SP_EL0` at the per-CPU block while
    it runs.
  - `make test-stackprot` (CI, both architectures): a stack overrun on
    purpose panics as one; `tools/stackprot-probe.py --old`.
  - Report: `docs/audit/2026-10-27-always-stackprot-report.md`.
- **A C compiler on the target (2026-10-27, roadmap 1.2 A1, its first two
  PRs).**
  - #468: TinyCC (`mob` at `e23dabed`) as a port (`ports/tcc/`), `cc` on
    the image with musl's headers, start files and libraries under `/usr`;
    `mkbootarchive`'s directory entries; AArch64 user code may read
    `CTR_EL0` and clean caches by address (`SCTLR_EL1.UCT`, `UCI`). The
    debug boot's shell test builds `hello.c` static and dynamic.
  - The second PR: `make test-selfhost`, A1's acceptance, on the installed
    system: static, dynamic and `dlopen` programs; tcc's `tests2` (x86-64
    125 passed, AArch64 126, the exclusions only the Makefile's own); tcc
    rebuilt from its source, rebuilding itself to the same bytes, and the
    same `hello` from both compilers. It found four defects in the port,
    fixed there: `runmain.o` not installed, a static tcc that could not
    `dlopen` for `-run`, `-run` mapping code writable and executable, and
    AArch64's `wchar_t`.
  - Report: `docs/audit/2026-10-27-a1-selfhost-report.md`.
- **The clang evaluation (2026-10-27, roadmap 1.2 A1, its last part).**
  A static musl clang and lld (LLVM 19.1.7), cross-built on the host
  (`tools/clang-eval/`), do not run on CosmoOS: exec refuses a program over
  16 MiB (MEM-11). With that limit raised in an uncommitted experiment
  they built and ran static, dynamic and `dlopen` programs and all of
  tcc.c on both architectures, at 45-60 s a run under TCG. Not adopted;
  tcc stays `cc`. Found: MEM-11, BUILD-8, and evidence for MEM-3 (a TLB
  shootdown panic during an 84 MB exec's populate). Report:
  `docs/audit/2026-10-27-a1-clang-eval-report.md`.
- **irqpoll: the drop and the raise as one step (2026-10-27).**
  `irqpoll-boost`'s eleven failures (nine on CI), each a 290 ms gap, were
  a worker switched out between dropping to the default priority and
  arming the timer that raises it again: the drop's own unlock is a
  preemption point. The two now run under `preempt_disable`.
  `irqpoll-drop-preempt` makes the switch at the drop deterministic
  (`irq_poll_test_on_drop`); `tools/irqpoll-drop-probe.py --old`. Report:
  `docs/audit/2026-10-27-irqpoll-drop-report.md`.
- **Long names in cosmofs (2026-10-28, roadmap 1.2 A2, its first PR).**
  Format version 15: a name of up to 255 bytes, as a head and up to four
  marked continuations in consecutive slots of one directory block, so a
  change is still one block's write. A pool is raised by its first name
  over 47 bytes and stays mountable by v1.0.14 until then; one below 11,
  or with a version-1 key block, keeps the old limit. The checker refuses
  malformed shapes before reading a name. Found by A2's experiment:
  BusyBox's tarball has 35 names over 47 bytes. Report:
  `docs/audit/2026-10-28-a2-longnames-report.md`.
- **Hard links and the native metadata calls (2026-10-28, roadmap 1.2 A2,
  its second PR; VFS-4, VFS-6).** `vfs_link`, on ramfs and cosmofs,
  through Linux's `link`/`linkat` and a native `SYS_link`; a file is dead
  only once its last name is gone; ramfs keeps one pin per file however
  many names. The native ABI gained `chmod`, `chown`, `utimes`, `umask`
  and `chroot`, and native creation now takes the umask. Report:
  `docs/audit/2026-10-28-a2-links-report.md`.
- **Nice values, their rules in Nova (2026-10-28, roadmap 1.2 A5's second
  PR, LX-13's interface).**
  - A process's nice value, -20..19, inherited by fork and spawn and kept
    by exec. Linux `getpriority`/`setpriority` for a process, a group or a
    user, with Linux's rules (`EPERM` for another user's process, `EACCES`
    below 20 - the target's `RLIMIT_NICE`, both lifted by `PRIV_PROC`);
    the rules are Nova's (`kernel/process/nice.nova`), the walks and
    calls C. `COSMO_RLIMIT_NICE` is new (default 0).
  - `/proc/<pid>/stat` reports priority 20 + nice and nice; BusyBox
    `nice` and `renice` are on, and `ps -o nice` shows the value.
  - The scheduler does not read it yet (A5's third PR). Tests: lxtest's
    nice block (failing first), ash.sh, `test_nice` (exhaustive).
  - Report: `docs/audit/2026-10-28-a5-nice-report.md`.
- **A weighted fair share at the default level, in Nova (2026-10-28,
  roadmap 1.2 A5's third PR, LX-13 done).**
  - `SCHED_PRIO_DEFAULT`, where every user thread runs, shares a CPU by
    Linux's weights (nice 0 = 1024): a vruntime per thread, the level's
    list in vruntime order, a tick of granularity, placement at the
    queue's minimum less 5 ms, the lead kept across a migration, a yield
    still behind every equal. The other 63 levels stay round-robin.
  - The weights and the virtual-time arithmetic are Nova's
    (`kernel/scheduler/fair.nova`); the lists, locks and the two new
    policy hooks C. Each thread carries its process's nice.
  - Measured (`sched-fair`): 0 against 5 shares 3.05 to 1 (Linux's
    weights: 3.06), 0 against 19 72 to 1 (68). A slowdown of aarch64
    boots by a yield mark set under interrupts off was found and fixed
    before review.
  - Tests: `sched-fair` (failing first), `process-nice-threads`,
    `test_fair`. Report: `docs/audit/2026-10-28-a5-fair-report.md`.
- **ps-nice waits for the exec (2026-10-28, a fix after A5's merge).**
  - Main's merge of #477 failed `busybox test (aarch64)`: `ps-nice` read
    `$!` while it was still the forked shell, before `nice` set the value
    and execed `sleep`. The check now waits until ps names it `sleep`.
  - `tools/ps-nice-probe.py` holds that window 0.3 s; `--old` fails
    `ps-nice` (0) and `renice-add` (2) on both architectures.
  - Report: `docs/audit/2026-10-28-ps-nice-report.md`.
- **net-login's RTC bound counts the century write (2026-10-28, a fix
  after #480's merge).**
  - Main's merge of #480 failed `net-login test (x86_64)` a second short
    after the reboot. edk2 writes the RTC's century register at every boot
    with the clock running, and QEMU's MC146818 then keeps the last set's
    sub-second phase: the RTC drops back by the time since `hwclock -w`
    modulo a second. The x86-64 allowance below is 3 s; AArch64 keeps 2 s.
  - `tools/rtc-century-probe.py` measures the rewind over qtest; `--old`'s
    2 s bound rejects the worst reading it allows.
  - Report: `docs/audit/2026-10-28-rtc-century-report.md`.
- **Nova's kernel library in a debug boot (2026-10-29, roadmap 2.0's
  N1 and N3).**
  - novac 0.2.0 (pinned since #488) has `static` items built at compile
    time and `lib/kernel`, Nova's library for this kernel's C API: the
    kernel heap, spin locks, irqsave spin locks and mutexes reached
    through guards, preemption and interrupt guards, per-CPU values,
    kernel objects and grace periods.
  - The self-test `nova-kcore` (`kernel/nova/kcore_test.nova`, named by
    `kcore_selftest.c`) uses each, as code built into the kernel: a
    table under a static spin lock, a static irqsave lock, this CPU's
    counter, boxed locks, a kernel object's clone and release, a grace
    period and a deferred free. A `PORTS` line can now ask for the
    library (`novac --kernel cosmoos`).
  - Lockdep's class table, at about 500 of 512 on main, overflowed on
    x86-64 with the test's classes added; it is now 640, and
    `lockdep-graph-bench`'s budget 30 s.
  - Report: `docs/audit/2026-10-29-nova-kcore-report.md`.
- **novac 0.3.1: static mutexes and object caches in Nova (2026-10-29).**
  - The pin moves to novac 0.3.1 (Nova's 0.3.0, ADR 0026 and 0027, and
    one fix). Nova's atomics are inline (`rt.h`), and enum values that may
    hold a pointer are built so that the analyzer follows them, so the
    four baselined reports in `kcore_test.c` are gone.
  - `MUTEX_INIT_AT(p, name)` in `mutex.h`: a mutex in static storage, as
    `mutex_init` leaves one; Nova's static `Mutex` uses it.
  - `nova-kcore` gains a static mutex, an object cache, and a C check that
    `MUTEX_INIT_AT` matches `mutex_init` member by member. Its first run,
    with 0.3.0, found that Nova's `ObjectCache` passed an alignment below
    `KMALLOC_MIN_ALIGN`, which `kmem_cache_create` refuses; 0.3.1 fixes it.
  - Report: `docs/audit/2026-10-29-novac-0.3.1-report.md`.
- **The object census and a recorded handle trace: SA2's first PR
  (2026-10-30).**
  - Roadmap 2.0 SA2 converts the object and handle layer to Nova; its
    acceptance needs a census and a differential test, which this adds
    first, in C.
  - `kobject_census`: kobjects initialised and not yet released, by type.
    Every self-test must leave each type no higher (2 s for late
    releases), except four listed leftovers with reasons.
  - It found creation failures that freed an initialised object by hand
    (`process_unbuild`, `vcpu_create`; now `kobject_discard`) and seven
    tests that never dropped a creator's reference or left a node behind.
  - `tests/host/test_handles.c`: the layer on the host, and a seeded trace
    of 10,000 operations whose digest a Nova version must reproduce.
  - Report: `docs/audit/2026-10-30-sa2-census-report.md`.
- **ceesafec 0.33.0 (2026-11-11, roadmap 1.3).**
  - The pin moves from 0.24.2 to 0.33.0, which has CeeSafe's read-only C
    objects (its ADR 0091) for the kernel's remaining C tables. `embed.h`
    joins the runtime files the build generates, since `rt.h` includes it.
  - No CeeSafe source changed; the 172 generated files match their sources.
  - Report: `docs/audit/2026-11-11-ceesafec-0.33.0-report.md`.

- **K1, first PR: the native system calls and the Linux socket calls in
  CeeSafe (2026-11-11, roadmap 1.3).**
  - `kernel/syscall/native.c` (2,148 lines) is left as the call table, the
    always-allowed list and the personality record (224 lines): its calls
    are `mmap.cee`, `io.cee`, `sockets.cee`, `procs.cee`, `sysctl.cee` and
    `personality.cee`.
  - `compat/linux/lxsock.cee`: the Linux personality's socket calls, the
    first section out of `syscalls.c` (4,223 lines left).
  - Report: `docs/audit/2026-11-11-k1-sa8-syscalls-report.md`.
- **K1, second PR: ceesafec 0.37.0 and the native call table in CeeSafe
  (2026-11-12, roadmap 1.3).**
  - The pin moves to ceesafec 0.37.0, which emits a plain static of
    integers `const` (CeeSafe ADR 0098).
  - `kernel/syscall/native.cee` replaces `native.c`: the table by index,
    the always-allowed list and `personality_native`, all in read-only
    data as they were in C.
  - Report: `docs/audit/2026-11-12-k1-native-table-report.md`.
- **K1, third PR: the Linux personality's calls in CeeSafe; SA8 done but
  for one table (2026-11-12, roadmap 1.3).**
  - `compat/linux/syscalls.c` (4,223 lines) is left as the Linux call
    table and `personality_linux` (311 lines). Its calls, the hooks the
    record names and the helpers they share are sixteen CeeSafe files
    (6,557 lines): `lxident`, `lxtime`, `lxproc`, `lxsys`, `lxpoll`,
    `lxmount`, `lxbase`, `lxmem`, `lxattr`, `lxname`, `lxtty`, `lxio`,
    `lxstat`, `lxfd`, `lxdir` and `lxhooks`.
  - The table names `lx_unknown` for a number with no call by a range
    initialiser: the copy made at the first Linux process and its lock
    are gone, and the table the record names is read-only data.
  - No C is left in `compat/` or `kernel/syscall/` but that table and
    record; roadmap 2.0's SA8 and 1.3's K1 are ticked with the exception
    written beside them.
  - Report: `docs/audit/2026-11-12-k1-linux-calls-report.md`.
- **T2: a faster place to boot, measured; neither chosen (2026-11-12,
  roadmap 1.3).**
  - QEMU's `hvf` on the Mac does not boot the AArch64 kernel: it has no
    GICv2, and with a GICv3 QEMU stops in `gicv3_init` on a post-index
    store to the distributor (backlog DRV-15).
  - KVM on a Linux host does not finish an x86-64 debug boot: four CPUs
    reset the machine, the emulated VT-d stops the virtio block driver,
    and with one CPU and no IOMMU 372 of 528 self-tests pass before a
    stop in `net-accept-race` (backlog SMP-7, DRV-18, TEST-25).
  - Those 372 tests take 71.4 s under KVM and 116.6 s under TCG on the
    same host: the self-tests wait on the clock (backlog TEST-26).
  - Report: `docs/audit/2026-11-12-t2-faster-boot-report.md`.
- **T1: `make matrix`, in the order that fails soonest (2026-11-12,
  roadmap 1.3).**
  - `scripts/matrix.sh` runs the validation matrix: the builds,
    `cee-check`, host tests, fuzzing and the analyser first, and the boots
    only if those pass, each once the load average is under the CPU count.
    One verdict line per step.
  - `MATRIX_REMOTE` runs the x86-64 half on a second machine, started
    detached there and its result fetched at the end.
  - Report: `docs/audit/2026-11-12-t1-matrix-report.md`.
- **R0, first PR: the upgrade from v1.0.14 tested, and 1.1.0's notes
  (2026-11-12, roadmap 1.3).**
  - `test-be` gains the stage `last`: the published v1.0.14 installs
    itself, upgrades to this build with its own `cosmo-upgrade`, the build
    boots, and its `--rollback` returns to v1.0.14 on the environment's
    root. `make test-upgrade` runs it on both architectures.
  - `docs/releases/v1.1.0.md`.
  - Report: `docs/audit/2026-11-12-r0-upgrade-from-last-report.md`.
- **R0, second PR: the quiet screen (2026-11-13, roadmap 1.3; the owner's
  request, for v1.1.0).**
  - A console sink has a log floor; the framebuffer console's is ERROR,
    so a screen shows the kernel's errors and what programs print, and
    the serial port and `dmesg` keep every line. `verbose` on the command
    line shows the log on the screen again.
  - The rules are CeeSafe (`kernel/core/fbrules.cee`), with fbcon.c's
    colour packing and font scale; `kernel/` has no more C than before.
    Self-test `console-log-floor`; `fb-switch` checks the cursor by a
    mark of its own.
  - Report: `docs/audit/2026-11-13-quiet-screen-report.md`.
- **R0 done: v1.1.0 (2026-11-13, roadmap 1.3).**
  - v1.1.0-rc2 and v1.1.0 tagged on `cb373fc1` (#518's merge); the
    Parallels VM upgraded v1.0.14 -> rc2 -> v1.1.0
    (`docs/guide/platforms.md`). rc1 (`bf595f3a`) was not proven: the
    owner asked for the quiet screen in the release first.
  - The release run's package-repository job failed for want of its key
    (backlog BUILD-10); a dispatch of `repository.yml` published the index.
- **Landing terminal, first PR: the screen's colours and escapes (2026-11-13;
  the owner's request after v1.1.0).**
  - The framebuffer console keeps colours per cell and obeys SGR colours,
    clear, cursor placement and moves, and erase to the end of a row;
    any other escape sequence draws nothing. The parser is CeeSafe
    (`kernel/core/fbrules.cee`); self-test `fb-escapes`, and
    `make test-display` reads a red word's pixels.
  - `kernel/core/cmdline.c` is CeeSafe (`cmdline.cee`), so `kernel/` has
    less C than before.
  - Report: `docs/audit/2026-11-13-screen-colours-report.md`.
- **Landing terminal, second PR: the welcome screen and the login (2026-11-13;
  the owner's request after v1.1.0).**
  - `/sbin/cosmo-console` (a script init runs with ash) is the console's
    session: on the live image the welcome screen and the shell; on an
    installed system root's password at the first boot (BusyBox
    `passwd`, SHA-512, `/etc/shadow` 0600), then BusyBox `login`, again
    after each logout. `/etc/profile` shows the welcome after a console
    login: `/bin/cosmo-welcome`, the CosmoOS logo and the machine's facts
    in colour. No C added; init only chooses the script.
  - The harness and the guide's runner answer the password and login
    prompts; a logged-in test boot ends with `kill -USR2 1`. U17.
  - Report: `docs/audit/2026-11-13-console-login-report.md`.
- **A wake whose thread moved under it (2026-11-14; main red on the v1.1.1
  notes' merge).**
  - `sched_wake` reads the thread's CPU again under the queue's lock (S36).
    With two wakers a thread could be woken, moved and blocked again
    between one waker's read and its lock, and was then queued on the CPU
    it had left: `rr_dequeue`'s assertions on two CPUs, in CI's `test-be`
    on AArch64 as the console's session started.
  - Self-test `sched-wake-moved` in CeeSafe (`kernel/scheduler/waketest.cee`)
    with a seam in `sched_wake`; `tools/wake-moved-probe.py`.
    `sched_migrate_result_name` moved to the same file: no C added.
  - Report: `docs/audit/2026-11-14-wake-moved-report.md`.
- **v1.1.1: the landing terminal released (2026-11-14).**
  - v1.1.1-rc1 and v1.1.1 tagged on `4e7b3cc6` (#523's merge), carrying
    #520 and #521; the Parallels VM upgraded v1.1.0 -> rc1 -> v1.1.1, chose
    root's password at the rc's first boot and logged in
    (`docs/guide/platforms.md`).
  - As for v1.1.0, the release run's package-repository job failed for want
    of its key (BUILD-10); a dispatch of `repository.yml` published serial 25.
- **R1, first PR: the release's QCOW2 and VMDK (2026-11-15, roadmap 1.3).**
  - `scripts/mkvmimages.py` (qemu-img; the VMDK's content id from the
    image's SHA-256, so the set stays reproducible), `make vm-images`, both
    in `make release`'s set; `QEMU_IMAGE_FORMAT`; `make test-images` checks
    each holds the image's bytes and boots it to the live shell (CI's
    `install` job). The CI image gains `qemu-utils`.
  - CI found qemu-img's CID printed unpadded (one draw in sixteen has seven
    digits): the script rewrites the descriptor's region whole, proved by
    `tests/host/test_mkvmimages.py` with a qemu-img that forces the draw.
  - A prototype ISO of v1.1.1's boot partition booted on QEMU and on
    Parallels; backlog DRV-19 and USR-11 found there.
  - Report: `docs/audit/2026-11-15-r1-vm-images-report.md`.
- **ceesafec pinned at 0.48.1 (2026-11-15).**
  - From 0.37.0, at the owner's request, before R1's ISO PR adds CeeSafe
    kernel code. No `.cee` source changed; the x86-64 release kernel's
    text is 1408 bytes smaller.
  - Report: `docs/audit/2026-11-15-ceesafec-0481-report.md`.
- **R1, second PR: the installer ISO (2026-11-15, roadmap 1.3).**
  - `cosmoos-<arch>.iso` in the release set: `scripts/mkiso.py` writes a
    UEFI El Torito CD (platform 0xEF, no emulation, the boot partition
    last) whose boot archive also carries the installed system's boot
    partition (`bootvol/`). The kernel registers it as `bootvol`, a
    read-only block device (`kernel/block/bootvol.cee`, CeeSafe), and
    blkctl flags it the boot device, so `cosmo-install`, unchanged,
    installs from the CD. No CD driver; the loader and the installer are
    unchanged (the C gate).
  - `make test-images` gains the ISO stage (live from the CD, installed,
    the ESP compared byte for byte, the disk booted alone and logged in);
    `QEMU_BOOT_MEDIA=cdrom`. Booted and installed on Parallels too.
  - The matrix found `test_blkctl` and `test_part` not linking the new
    calls; each now checks them outside its C digest.
  - Report: `docs/audit/2026-11-15-r1-installer-iso-report.md`.
- **TEST-28: frames where boot-time code ran (2026-11-15, #528).**
  - The four-CPU x86-64 debug slow mode was QEMU's translator, not the
    compiler (ceesafec 0.37.0 to 0.50.0 compared) nor the scheduler: the
    boot thread's `struct thread`, written by every debug interrupt
    save/restore, sometimes sat in a frame where firmware code had run,
    and QEMU kept every store to that page on its slow path.
  - `kernel/memory/bootframes.cee` (CeeSafe; `pmm.c`'s `mark_deferred`
    moved there too) reads and stores back every word of the
    LOADER_RECLAIMABLE frames before the kernel uses them (M52);
    `pmm-boot-code` and `tools/boot-code-frames-probe.py`.
  - AArch64's own slow `cosmofs-replay`, met while validating and on
    main too, is a different mechanism (`crc32c`'s table sharing a slot
    of QEMU's software TLB with its buffer): backlog TEST-29.
  - Report: `docs/audit/2026-11-15-test28-boot-code-frames-report.md`.
- **The VMDK's second CID draw (2026-11-16).**
  - qemu-img rewrites the CID it drew in place with a second draw
    (`vmdk_write_cid`); a second CID two or more digits shorter leaves up
    to six bytes of the first text after the new NUL, which
    `scripts/mkvmimages.py` refused (#528's AArch64 release set, run
    43827130336). The script now accepts exactly those bytes and still
    pads them away; `tests/host/test_mkvmimages.py` models the rewrite.
  - Report: `docs/audit/2026-11-16-vmdk-redraw-report.md`.
- **ceesafec pinned at 0.57.1 (2026-11-16).**
  - From 0.48.1, at the owner's request. No `.cee` source changed; every
    kernel object on both architectures, release and debug, is the same
    code and data under both compilers.
  - Report: `docs/audit/2026-11-16-ceesafec-0571-report.md`.
- **R2, first PR: a disk that grew keeps its partitions (2026-11-18, roadmap 1.3).**
  - The design note for R2 (`docs/userland/design.md`, "First boot without
    a console"): the owner chose a prebuilt installed image that grows,
    and a seed read from ISO 9660 or FAT.
  - `gpt.cee` (CeeSafe) accepts a table whose backup header is where the
    primary says, past the usable range and short of the last sector (an
    image copied to a larger disk), and reports it in `gpt_table.backup_lba`;
    `part.cee` logs the disk as grown. A backup past the end or inside the
    usable range is refused with its own reason.
  - `cosmo-grow --table` (`cosmo-grow.cee`, the first whole user programs
    in CeeSafe with `hostname.cee`), run by init before the root is
    unlocked or mounted: a table exactly as `gpt_build` writes it moves to
    the disk's end, backup first, and the root partition, when last, grows
    to it. The C init needs is offset by porting `hostname` and
    `kernel/core/fwcfg.c` (the CeeSafe rule's gate).
  - The root's pool grows too: init mounts it with `COSMO_MOUNT_GROW`, and
    a pool of one plain member takes its device's size as its member table
    loads, committed by the mount. `statfs` counted bitmap padding as
    capacity (a 48891-block root showed 65024); it sums the members' blocks
    now (`tools/statfs-span-probe.py`).
  - `test-install`'s `grow` and `grow-again` stages (a copy four times as
    long: the table, the pool, `df`, 208 MiB written, checked clean and
    read back at the next boot).
  - Report: `docs/audit/2026-11-18-r2-grown-disk-report.md`.
- **R2, second PR: a static IPv4 address from user space (2026-11-19, roadmap 1.3).**
  - `/dev/net/tapctl` takes `COSMO_NETCTL_IPV4_SET` (`struct
    cosmo_netctl_ipv4`; `tap.cee`'s `ctlIpv4`): the machine's own interface
    by name, not loopback or a guest's tap; its DHCP client stops, then the
    address, the prefix's mask and the gateway are set. The snapshot
    version stays 8.
  - The CeeSafe rule's offset: `pipe_floor.c` folded into `pipe.cee` (its
    `kobject_io_type` tables as read-only statics, ADR 0091).
  - Report: `docs/audit/2026-11-19-r2-static-ipv4-report.md`.
- **R2, third PR: the NoCloud seed (2026-11-19, roadmap 1.3).**
  - `seed.cee` (ISO 9660 and FAT readers, the YAML subset) and
    `cosmo-seed.cee`, both CeeSafe user code: `/etc/rc` runs `cosmo-seed`
    before `svc boot`; the host name and SSH keys once per instance id,
    the network (`IPV4_SET`, `/etc/resolv.conf`) at every boot with a
    seed; no seed, nothing said.
  - `tools/mkseed.py` writes seeds with no host tools; `test_seed`
    (`make host-test`) reads every layout it writes and damaged ones.
  - The CeeSafe rule's offset: `sync.c` ported whole.
  - Report: `docs/audit/2026-11-19-r2-seed-report.md`.
- **R2, fourth PR: the cloud image and `make test-cloud`; R2 done (2026-11-19, roadmap 1.3).**
  - `scripts/mkcloudimage.py` (`make cloud-image`): the live image installs
    itself on a 256 MiB disk in QEMU, as `cosmoos-ARCH-cloud.qcow2`. Not
    byte-reproducible, so outside `make release`'s set: the release
    workflow's `cloud` job makes it from the published live image, boots
    it, and `publish` signs it into `SHA256SUMS`.
  - `make test-cloud` (`tests/boot/cloud_test.py`; CI, in the `net-login`
    job): the image on a disk four times its size with an ISO seed (ssh by
    the seed's key to the seed's address, its host name, `df` the grown
    root), again with a FAT seed (nothing applied twice), and with no seed.
  - R2 ticked in `docs/roadmap-1.3.md`.
  - Report: `docs/audit/2026-11-19-r2-cloud-report.md`.
- **R3, first PR: cross-built ports as packages; nano, curl and git (2026-11-19, roadmap 1.3).**
  - `pkgbuild.py pack --package FILE --root STAGE` and `make server-ports`:
    ports built statically from pinned upstream archives become a signed
    repository of their own (`$(OUT)/pkg/server`), not in the boot archive.
  - zlib 1.4 and ncurses 6.6 (linked in); the packages nano 9.3, curl
    8.23.0 (mbedTLS) and git 2.56.1 (libcurl).
  - `make test-ports` (`tests/boot/ports_test.py`; CI job `ports`, debug
    without self-tests): installed with `pkg` over HTTPS on an installed
    system; nano under an ssh pty, curl over HTTPS and a refused CA, git
    clone, commit and fsck; no missing Linux call from a port (the line now
    names the process). Backlog LX-26, LX-27 (the base system's `sendfile`
    and `execveat`), LX-28 (no inotify).
  - Report: `docs/audit/2026-11-19-r3-ports-report.md`.
- **R3, second PR: OpenSSH's clients and sshd as packages (2026-11-19, roadmap 1.3).**
  - `openssh-client` (ssh, scp, sftp, ssh-keygen, ssh-keyscan, ssh-agent,
    ssh-add) and `openssh-server` (sshd, sshd-session, sshd-auth; depends on
    the client), from a second build of the pinned OpenSSH 10.6p1 with zlib
    and without OpenSSL; the base system's `sftp-server` is unchanged.
  - `/etc/svc/sshd` runs `/etc/ssh/start`: the `sshd` user, `/var/empty` and
    the Ed25519 host key once, then `svc stop dropbear` and sshd on port 22.
  - `make test-ports` step s: dropbear's banner, then OpenSSH's after `svc
    start sshd`; a key login and scp both ways from the host, a forward
    refused; the target's own ssh-keygen. Backlog NET-25 (ssh and scp over
    the target's loopback do not end), USR-12
    (a bare `scp` is dropbear's).
  - Report: `docs/audit/2026-11-19-r3-openssh-report.md`.
- **R3, third PR: the ports repository in the release set and the published repository; R3 done (2026-11-20, roadmap 1.3).**
  - `scripts/mkrelease.py` writes `cosmoos-ARCH-ports.tar` (the ports
    repository's INDEX and packages) into the set and its `SHA256SUMS`.
  - `scripts/publish-repo.py` checks the tar's INDEX against the release
    key and each package against its stanza, refuses a name or file
    boot.tar's repository has, and publishes one INDEX of both.
  - `scripts/check-reproducible.sh` builds the ports in both trees and
    compares `pkg/server/INDEX`; CI's release-set job's limit is 60
    minutes.
  - R3 ticked in `docs/roadmap-1.3.md`.
  - Report: `docs/audit/2026-11-20-r3-publish-report.md`.
- **TEST-31: completion's self-test timed the wait from after the completer existed (2026-11-20).**
  - Main red (run 44718105032, x86-64 stress, `clock_since_ns(t0) >=
    MS(10)` at 11 ms): `t0` was read after `thread_create`, so the part
    of the completer's 10 ms sleep before it went unmeasured.
  - `t0` is now read before `thread_create`; the test's waiter arrives
    9 ms into the completer's sleep, now 30 ms, which fails the old order
    on every boot and still leaves the wait pending;
    `tools/completion-wait-probe.py`. `io-poll` has the same order with
    a 10 ms margin: backlog TEST-32.
  - Report: `docs/audit/2026-11-20-test31-completion-report.md`.
- **LX-29: SA_RESTART restarted the calls Linux never restarts (2026-11-21).**
  - Found on v1.1.2-rc1 on the Parallels VM: `svc start sshd` failed
    because dropbear kept port 22. Its SIGTERM handler (`SA_RESTART`, from
    musl's `signal()`) ran, and the kernel restarted its `select`.
  - `poll`, `ppoll`, `select`, `pselect6`, `epoll_wait`, `epoll_pwait`,
    `nanosleep`, `clock_nanosleep`, `rt_sigsuspend` and `pause` now mark
    the call's number on `-EINTR`: restarted after a stop, never after a
    handler, as on Linux (signal(7)); lxtest's block for them and
    `tools/eintr-norestart-probe.py`.
  - Report: `docs/audit/2026-11-21-lx29-eintr-norestart-report.md`.
- **The old Pages address mirrored, for the move to CeeSafe (2026-11-21).**
  - GitHub Pages does not follow a transferred repository, and installed
    systems read `https://vkuttyp.github.io/CosmoOS/`. The site is copied
    to the `CosmoOS/` folder of the owner's user site
    (`vkuttyp/vkuttyp.github.io`), and `repository.yml` keeps it the same
    on every publish and re-sign, with the `release` environment's
    `COSMOOS_MIRROR_TOKEN`. The project site shadows the folder until the
    transfer. The order of the move: `docs/development.md`, "The
    project's addresses".
- **The project's addresses after the move to CeeSafe (2026-11-21).**
  - The repository is `CeeSafe/CosmoOS` and its site
    `https://ceesafe.github.io/CosmoOS/`; the old site is the mirror of
    #543. `cosmo-release.conf`, `cosmo-install`'s `repos.conf` line,
    `cosmo-upgrade`'s default, the CI image's name, the scripts, the boot
    tests and the guides name the new address.
  - `cosmo-upgrade` moves the old prefix to the new one in
    `/etc/pkg/repos.conf` and `/etc/cosmo-release.conf` after bringing
    the root to a release (`userland/system/upgrade_conf.cee`; the text's
    rewrite is `upgrade_parts.cee`'s, with the boot archive's ustar fields
    moved there from `cosmo-upgrade.c`; `test_upgrade_parts`).
  - Report: `docs/audit/2026-11-21-ceesafe-addresses-report.md`.
- **Roadmap 1.2 C1: the VMX backend executed, guest fidelity, two vCPUs, PCID (2026-12-07).**
  - The VMX backend ran for the first time, on an Intel i7-4700HQ as a
    Hyper-V generation 2 guest with nested VT-x (`tools/hyperv-vmx-run.sh`;
    no hosted runner offers nested VT-x, so this run stands in for a CI
    job, as the owner chose). Bring-up fixes: the guest's CR0 fixed-1 set
    without PE/PG under unrestricted guest, no `ACK_INTR_ON_EXIT`, VMCALL
    in the Intel guests, the interrupt shadow cleared at the next entry
    rather than from `skip_instruction`, a CR0 guest/host mask of only the
    bits a guest may not change. Hyper-V also needed the loader to hand
    the kernel `EfiLoaderData` (its firmware fails ExitBootServices on
    OS-defined memory types), the TSC and APIC frequencies from its MSRs
    (no PIT), and the AP trampoline's GDT descriptors marked accessed.
  - VIRT-2: MOV-DR, RDPMC (`#GP`, both backends), WBINVD, RDTSCP, string
    I/O one element at a time through the guest's paging, no error code
    on exceptions injected into real mode; `hv-guest-dr`,
    `hv-guest-leaves`, `hv-guest-string`.
  - VIRT-3: `hv-guest-smp-pio`, two vCPUs of one VM on two host CPUs.
    QEMU 11.1's multi-threaded TCG corrupts two parallel VMRUNs (flakes.md,
    VIRT-11), so under TCG both run on one host CPU.
  - MEM-7: PCID with INVPCID (12-bit tags) where the CPU has both;
    `asid-shootdown` checks that a shootdown reaches a CPU that switched
    away from the space (an INVLPG-only handler fails it).
  - Backlog: DRV-20, DRV-21, BLK-12, NET-27, USR-14 and MEM-12 (failures
    seen only under Hyper-V), NET-26, MEM-13, VIRT-11.
  - First pushed with its new code in C, which the CeeSafe rule forbids
    (CI's `cee-share`); reverted and redone: string I/O, the x86 guest
    tests and `asid-shootdown` in CeeSafe, and for the arch and loader C
    that stays, `pipetest`, `hidtest`, `vintr` and the loader's
    `display_pick` ported (the loader's first CeeSafe, with its panic hook
    in `FLOOR`). ceesafec pinned at 0.95.65.
  - Report: `docs/audit/2026-12-07-c1-vmx-report.md`.
- **ceesafec pinned at 0.95.67 (2026-12-07).**
  - From 0.95.65, at the owner's request for the latest release; 0.95.67
    adds CeeSafe's `--target uefi` and imports of C-reserved names, both
    raised by the kernel's CeeSafe port. No `.cee` source changed; the
    kernel's generated C differs from 0.95.65's only in comments and in
    hosted-only runtime code under `!CEE_FREESTANDING`.
  - Backlog: BUILD-12 (Homebrew clang 23's new warning) and BUILD-13 (no
    analysis baseline for the Mac's current Apple clang).
  - Report: `docs/audit/2026-12-07-ceesafec-0.95.67-report.md`.
- **CeeSafe port, first batch: cred, extable, modsig and ksym (2026-12-07).**
  - The owner's porting unit, its "pure-logic batch": four kernel C files
    (307 lines) become `cred.cee`, `extable.cee`, `modsig.cee` and
    `ksym.cee`, unchanged in behaviour, their C layouts checked by
    `@cvalue`. The linker scripts' reserved `__ex_table_*` and
    `__ksymtab_*` bounds are renamed `kernel_ex_table_*` and
    `kernel_ksymtab_*`.
  - Raised CeeSafe ADRs 0327 (`--target uefi`) and 0328 (imports of
    reserved C names), released in ceesafec 0.95.67.
  - Backlog: BOOT-11 (`keyring.c`, compiled into the UEFI loader, stays
    C). Flakes: a third sighting of the shared Linux host's x86-64 300 s
    timeouts.
  - Report: `docs/audit/2026-12-07-cee-port-cred-extable-modsig-ksym-report.md`.
- **Roadmap 2.0 VM0: `/dev/vmm` for a VM engine (2026-12-07).**
  - What a user-space engine (CeeVM's, to be ported; the owner's type-1
    plan) needs beyond copies and exits, all in CeeSafe: guest memory
    backed by a memory file the engine maps (`SYS_vm_mem_file`,
    `memfile.cee`: ramfs page-cache pages, the file held against
    truncation), ioevents and irqfds (`SYS_vm_ioevent`, `SYS_vm_irqfd`,
    `evchan.cee`), MSIs (`SYS_vm_msi`, `msi.cee`), and a native
    `SYS_eventfd`.
  - Self-tests `hv-mem-file`, `hv-guest-msi`, `hv-guest-evchan`; the
    acceptance is `vmmtest`, a CeeSafe user program (`HVTEST: vmm ok`).
  - Report: `docs/audit/2026-12-07-vm0-report.md`.
- **CeeSafe port: keyring in the loader, and bootarchive** (2026-12-08,
  `cee-port-2`, the porting unit's third PR):
  - `keyring.c` becomes `keyring.cee`, and the UEFI loader compiles its
    generated C beside the kernel's (BOOT-11 struck); `bootarchive.c`,
    the boot archive's ustar parser, becomes `bootarchive.cee`, reading
    each header as bytes at ustar's offsets. Behaviour unchanged.
  - Validated on the owner's Mac mini (Debian 13, CI's toolchain) on
    both architectures, `make test-security` included; merged on that
    validation, as the owner asked, without waiting for PR CI.
  - Report: `docs/audit/2026-12-08-cee-port-keyring-bootarchive-report.md`.
- **ceesafec pinned at 0.95.69 (2026-12-08).**
  - From 0.95.67; 0.95.69 carries CeeSafe's ADR 0330 (its hosted runtime
    compiles against CosmoOS's libc again, for CeeVM's `cosmoengine`,
    roadmap 2.0 VM3). No `.cee` source changed; the kernel's generated C
    differs only in comments and in `CEE_COSMOOS` branches this tree does
    not define.
  - Validated on the owner's Mac mini on both architectures and under
    Hyper-V; merged on that validation, as the owner asked.
  - Report: `docs/audit/2026-12-08-ceesafec-0.95.69-report.md`.
- **CeeSafe port: bootfs and jitter** (2026-12-08, `cee-port-3`, the
  porting unit's fourth PR):
  - `bootfs.c`, the kernel's `root=` resolution and root mount, becomes
    `bootfs.cee`; `jitter.c`, the jitter entropy source's estimators
    (MCV, lag, the repetition-count test) and sampler, becomes
    `jitter.cee`. Behaviour unchanged: the estimators matched `main`'s C
    on 200000 host inputs, and 13 `root=` command lines gave the same
    `root:` line on both.
  - Validated on the owner's Mac mini on both architectures,
    `test-security`, `test-install` and `test-entropy` included; merged
    on that validation, as the owner asked.
  - Report: `docs/audit/2026-12-08-cee-port-bootfs-jitter-report.md`.
- **VM4, first PR: x86 MMIO exits described in the kernel** (2026-12-08,
  `vm4-mmio-decode`; roadmap 2.0 VM4, the x86 guest platform):
  - `mmiodec.cee` reads the instruction at CS:RIP through the guest's
    paging and decodes the MOV forms, so an x86 MMIO exit carries its
    size, register and value as AArch64's do; kernel devices (VM4's
    local APIC next) can complete them, and the owner gets the rest
    described. The rest keeps size 0, as before.
  - The CeeSafe rule's offsets: `vcpu_emulate_msr` moves to `msr.cee`,
    `kernel/process/itimer.c` becomes `itimer.cee`.
  - Self-test `hv-guest-mmio`; backlog VIRT-12.
  - Report: `docs/audit/2026-12-08-vm4-mmio-decode-report.md`.
- **CeeSafe port: the LZ4 compressor and /dev/rtc0** (2026-12-08,
  `cee-port-4`, the porting unit's fifth and last PR):
  - `lz4.c` becomes `lz4.cee`, so LZ4 is all CeeSafe; `rtcdev.c`, whose
    `RTC_SET_TIME` takes a struct rtc_time from user space, becomes
    `rtcdev.cee`. Behaviour unchanged: 0 mismatches against `main`'s C
    over 200000 compressor inputs and 1000000 rtc ioctls.
  - The compressor is 1.10x the C on arm64 (0.90-0.97x on x86-64 under
    Rosetta); the owner accepted it, and roadmap-2.0 records the numbers.
  - flakes.md: the fourth sighting of `lxpty` check 35, on main's
    `bf424dc5`.
  - Report: `docs/audit/2026-12-08-cee-port-lz4-rtcdev-report.md`.
- **CeeSafe port, user-facing ABI: the signalfd and the timer object**
  (2026-12-08, `cee-abi-1`; the second porting unit's first PR, the
  unit the owner chose after the first used its five):
  - `kernel/io/signalfd.c` becomes `signalfd.cee`. Its read fills
    `signalfd_siginfo` records through a bounds-checked slice of the
    read buffer. `kernel/io/timerobj.c` (the timerfd's object) becomes
    `timerobj.cee`, with its expiry callback `@context(irq)`.
  - The C spinlocks and mutex stay, taken as before.
  - Behaviour unchanged: 0 mismatches against `main`'s C on 200000 host
    cases each. A one-constant mutant gave 22820 mismatches for the
    signalfd and 25417 for the timer object.
  - Report: `docs/audit/2026-12-08-cee-abi-signalfd-timerobj-report.md`.
- **CeeSafe port, user-facing ABI: /dev/console, /dev/tty and System V
  shared memory** (2026-12-08, `cee-abi-2`; the unit's second PR):
  - `kernel/tty/ttydev.c` becomes `ttydev.cee`: the two terminal nodes
    and the "which terminal is this handle" answers the native and
    Linux calls share.
  - `kernel/ipc/shm.c` becomes `shm.cee`. The segment record is
    private to the file, and C sees only `struct shm_segment *`. Its
    list walks compare against the head as `list_for_each_entry` does,
    after the library's `List.next` cost 1.10x on x86-64.
  - Behaviour unchanged: 0 mismatches against `main`'s C over 200000
    host cases for the terminal nodes and 50000 call sequences for shm.
    Mutants gave 12491 and 41618.
  - Report: `docs/audit/2026-12-08-cee-abi-ttydev-shm-report.md`.
- **CeeSafe port, user-facing ABI: the native signal ABI** (2026-12-08,
  `cee-abi-3`; the unit's third PR):
  - `kernel/process/native_signal.c` becomes `native_signal.cee`: the
    frame a handler runs on, `sigaction`, `sigprocmask`, `sigpending`
    and `sigreturn`. The frame keeps the C's layout byte for byte, with
    the register area `sizeof(struct arch_user_regs)` from the C
    compiler.
  - One difference no build can reach: `sigreturn` restores an FP/SIMD
    image only if it fits the frame's 640 bytes. The C would have read
    past the frame for an image larger than any architecture has.
  - Codex's review held the first version to "`unsafe` only at the
    boundary". The registers, the signal record and the call's
    arguments now become slices and borrows in the exported functions.
  - Behaviour otherwise unchanged: 0 mismatches against `main`'s C over
    200000 host cases per architecture; mutants gave 2984 and 73131.
    Speed 0.93x of the C.
  - Report: `docs/audit/2026-12-08-cee-abi-native-signal-report.md`.
- **VM4, second PR: the local APIC in the kernel** (2026-12-08,
  `vm4-lapic`; roadmap 2.0 VM4):
  - `vlapic.cee`: a VM whose owner asks (`SYS_vm_irqchip`, before its
    first vCPU) gives each vCPU a local APIC: the xAPIC page and the
    x2APIC MSRs, TPR/PPR and IRR/ISR/TMR, the one-shot, periodic and
    TSC-deadline timer on a host timer, fixed IPIs; the run loop offers
    the APIC's highest vector above PPR, and HLT waits in the kernel.
    A VM without one keeps the flat pending set.
  - CPUID's emulation moves to `cpuid.cee` (with the APIC's bits) and
    `kernel/core/utsns.c` becomes `utsns.cee`: the CeeSafe rule's offsets.
  - Self-test `hv-guest-lapic`.
  - What Linux in CeeVM's engine needed: a ramfs mount with no page
    budget, `cpu MHz` in x86 `/proc/cpuinfo`, CPUID without MCE/MCA or
    the speculation controls and with leaf 0xD's component sub-leaves,
    the APIC timer's re-arm; and under Hyper-V, four VMX defects older
    than VM4: descriptor-table and INVLPG exiting, INVPCID off, and the
    guest's SYSCALL MSRs never loaded. Alpine boots to a shell in QEMU
    and on the VMX host.
  - Report: `docs/audit/2026-12-08-vm4-lapic-report.md`.
- **VM5, first PR: UEFI firmware in CeeVM's engine** (2026-12-08,
  `vm5-uefi`; roadmap 2.0 VM5):
  - What OVMF (UEFI on QEMU's Q35, in CeeVM's cosmoengine) found, none
    of it reachable by a directly booted Linux: SVM reported a cached
    EFER without LMA; VMX had no control-register exit handler and let
    a guest enter long mode itself (which wedged Hyper-V); Hyper-V's
    INS/OUTS information is 0; TSC_AUX had no home on VMX; PLATFORM_ID
    and FEATURE_CONTROL #GP'd.
  - `crwrite.cee` (CR accesses), and `console_obj.c` becomes
    `console_obj.cee`: the CeeSafe rule's offset.
  - Under Hyper-V, OVMF boots Alpine through fw_cfg with ACPI to its
    shell.
  - Report: `docs/audit/2026-12-08-vm5-uefi-report.md`.
- **VM5, second PR: a guest's access to its own memory** (2026-12-09,
  `vm5-flash`; roadmap 2.0 VM5):
  - `SYS_vm_mem_protect` (`memprot.cee`): pages a VM has, remapped for
    the guest read and execute only, not at all, or everything again;
    what a NOR flash holding UEFI's variables needs (CeeVM's
    cosmoengine), as `hv_vm_protect` serves CeeVM's macOS engine.
  - Self-test `hv-mem-protect` (`guest_rom.S`).
  - Report: `docs/audit/2026-12-09-vm5-flash-report.md`.
- **VM5, third PR: a guest's MTRRs** (2026-12-09, `vm5-mtrr`; roadmap
  2.0 VM5):
  - `msr.cee`: MTRRcap (8 variable ranges, fixed, WC), MTRRdefType, the
    fixed ranges and the variable pairs, kept per vCPU (`vcpu.mtrr`).
    UEFI's CpuDxe sets cache types only where MTRRs are; OVMF's runtime
    MMIO (CeeVM's host-kept UEFI variables) needs one.
  - Self-test `hv-guest-mtrr` (`guest_mtrr.S`).
  - AArch64's `pci.c` ported (the CeeSafe rule's offset).
  - Report: `docs/audit/2026-12-09-vm5-mtrr-report.md`.
- **VM5, fourth PR: guest memory above 4 GiB** (2026-12-09, `vm5-memory`;
  roadmap 2.0 VM5):
  - `HV_GPA_LIMIT` 64 GiB on x86 (EPT and NPT walk four levels), 4 GiB on
    AArch64 still; moved to `hv_internal.h`, its only users' header.
  - `hv-mem-protect` also checks regions at 4 GiB and under 64 GiB.
  - `hv-probe` ported to CeeSafe (`hvprobe.cee`).
  - `hyperv-vmx-run.sh --memory GiB`.
  - The page cache's hash grows with the file (a 2 GiB memory file filled
    in quadratic time with 32 buckets).
  - Backlog VIRT-13: the intermittent Linux stall under Hyper-V.
  - Report: `docs/audit/2026-12-09-vm5-memory-report.md`.
- **VM5, fifth PR: VMX's registers r8-r15, and an interrupt an exit cut
  short** (2026-12-09, `vm5-redeliver`; roadmap 2.0 VM5; VIRT-13 closed):
  - `vmx.c`: the registers by number cover r8-r15. A decoded MMIO read
    into them was dropped; Linux's HPET ID read into r12d then gave it
    up to 32 channels, one a phantom per-CPU timer that never fired,
    and the guest's tick stopped (about one boot in four under Hyper-V).
  - `vmx.c`: an event whose delivery an exit cut short (IDT-vectoring
    information) is delivered again, as SVM's EXITINTINFO already was.
  - Self-tests: `hv-guest-mmio` checks the sixteen registers both ways,
    and its guest goes on in long mode (the first 64-bit test guest)
    through r8-r15; `hv-guest-lapic` cuts an MSI's delivery short (`R`).
  - The 8259 PICs ported to CeeSafe (`pic.cee`; the CeeSafe rule's
    offset).
  - Report: `docs/audit/2026-12-09-virt13-redeliver-report.md`.
- **DRV-20: Hyper-V's VMBus and its SCSI disks** (2026-12-09,
  `drv20-vmbus`; for roadmap 2.0 VM5's Windows work):
  - `drivers/vmbus/vmbus.cee`: VMBus (SynIC, protocol 5.x, offers,
    GPADLs, rings) and storvsc (disks and CD-ROMs as `sd<letter>`),
    CeeSafe in the kernel image, started by `bootfs_disks_ready`.
  - `hvcall.S` per architecture: the hypercall page, CPUID and MSRs on
    x86-64; stubs on AArch64.
  - `hyperv-vmx-run.sh --disk/--dvd`; acceptance test
    `tools/hyperv-vmbus-test.sh`.
  - Backlog DRV-20 closed for storage; DRV-22 (netvsc) filed.
  - Report: `docs/audit/2026-12-09-drv20-vmbus-report.md`.
- **VMX: the guest's CR2 is the guest's** (2026-12-17, `vmx-cr2`; for
  roadmap 2.0 VM5's Windows work):
  - `vmx_run.S` carries CR2, which has no VMCS field. A guest could read
    the host's last fault address as its own: Windows 11 Setup's random
    0xC0000005.
  - `hv-guest-dr` checks CR2 both ways.
  - Backlog TEST-34 filed: two tests expect the 64-handle table.
  - Report: `docs/audit/2026-12-17-vmx-cr2-report.md`.
- **TEST-34: the self-tests probe the 1024-handle bound** (2026-12-19,
  `test34-handles`):
  - `objects` and init's suite still probed #584's old 64-handle bound;
    they now probe `HANDLE_TABLE_MAX`, and main reaches `SELFTEST: PASS`.
  - Follow-up `test34-lxtest`: the Linux suite expected `RLIMIT_NOFILE`
    to be 64; it expects 1024, and QEMU's `make test` passes again.
  - Backlog TEST-34 closed.
  - Report: `docs/audit/2026-12-19-test34-handles-report.md`.
- **NET-28: a closing listener resets a handshake's last ACK** (2026-12-19,
  `net28-close-race`):
  - An ACK reaching a listener between `tcp_close`'s passes was dropped as
    if its queue were full, leaving the client established; it is reset.
  - `net-nonblock` closes listeners mid-handshake, eight rounds of 40.
  - Backlog NET-28 closed; NET-29 filed (a full queue drops the same ACK).
  - Report: `docs/audit/2026-12-19-net28-close-race-report.md`.
- **i8042: the touchpad is asked again** (2026-12-19, `i8042-retry`; for
  roadmap 2.0 VM5's laptop host):
  - The pointer's answers come from its own port; a resend is honoured,
    and a silent pointer is reset and asked again. The interrupts are on
    before the controller raises them, and the buffer is drained after.
  - Its build met NET-28's window in `net-nonblock` every time; fixed by #595.
  - Report: `docs/audit/2026-12-19-i8042-retry-report.md`.
- **NET-29: a full accept queue leaves a SYN unanswered** (2026-12-19,
  `net29-full-queue`):
  - A SYN that finds the queue full goes unanswered and the client's SYN
    retransmit gets it in later; a completing ACK that finds it full is
    reset, as a closing listener's are (NET-28). A closing listener resets
    a SYN at once.
  - `net-nonblock` and `net-accept-order` check both; `test_tcp`'s digest
    recorded again.
  - Backlog NET-29 closed; TEST-35 filed (`test_socket` does not link).
  - Report: `docs/audit/2026-12-19-net29-full-queue-report.md`.
- **TEST-35: the host tests run to the end again** (2026-12-19,
  `test35-socket-stubs`):
  - `test_socket` stubs `tcp_setopt` and `tcp_getopt`, and links again.
  - Two digests gone stale while nothing ran recorded again, with the
    commits that moved them: socket (`46890969`), blkctl (#582, #588).
  - Backlog TEST-35 closed.
  - Report: `docs/audit/2026-12-19-test35-host-tests-report.md`.
- **BUILD-10: a release run's repository job gets the release key** (2026-12-19,
  `build10-release-key`):
  - `release.yml`'s `repository` job hands `repository.yml` `secrets: inherit`:
    handed none since BUILD-2, it read an empty key in every release since
    v1.1.0-rc2. The next release run confirms it.
  - Backlog BUILD-10 closed.
  - Report: `docs/audit/2026-12-19-build10-release-key-report.md`.
- **LX-4: dup2, dup3 and F_DUPFD are bounded by RLIMIT_NOFILE** (2026-12-19,
  `lx4-dup2-rlimit`):
  - The Linux personality's `dup2`/`dup3` to a target at or above the limit
    are `EBADF`, `F_DUPFD` from one `EINVAL`, its search below the limit.
  - lxtest checks each with the limit at 8.
  - Backlog LX-4 closed.
  - Report: `docs/audit/2026-12-19-lx4-dup-rlimit-report.md`.
- **NET-26 and NET-30: net-accept-race fails instead of hanging; a cached
  handshake at a full queue is admitted** (2026-12-19, `net26-race-deadline`):
  - `net-accept-race` waits at most 5 s for each connection, on the listener's
    queue (`ksock_wait_acceptable`), and reports the counts on a miss.
  - The deadline found NET-30: NET-29 reset a cached handshake whose ACK a
    CPU's worker handled after the next client's SYN. It is admitted now;
    `net-accept-order` checks it.
  - Backlog NET-26 and NET-30 closed.
  - Report: `docs/audit/2026-12-19-net26-accept-race-report.md`.
- **NET-25: ssh and scp to the system's own sshd over loopback** (2026-12-20,
  `net25-loopback-ssh`):
  - `test-ports` step s runs the target's own `ssh` and `scp` (200000 bytes
    both ways) to its own sshd, each in a 90 s timeout; both end on main, on
    x86-64 and AArch64.
  - Also found: every install failed at the ESP copy since #588 (ERANGE), fixed
    by #601.
  - Backlog NET-25 closed.
  - Report: `docs/audit/2026-12-20-net25-loopback-ssh-report.md`.
- **NET-23: `net-tcp-delack` counts the client's own segments** (2026-12-20,
  `net23-delack-own-counts`):
  - The acknowledgement is timed by the client pcb's own `segs_in` and a
    retransmission checked by its own `retransmits`, not `tcp_get_stats`'s
    host-wide counts, which another pcb's traffic also moves.
  - Backlog NET-23 closed.
  - Report: `docs/audit/2026-12-20-net23-delack-own-counts-report.md`.
- **LX-3: a sleep that a stop interrupts ends at its own end** (2026-12-20,
  `lx3-nanosleep-restart`):
  - A relative `nanosleep` or `clock_nanosleep` interrupted with `-EINTR`
    records its end in `thread.syscall_resume` and is restarted as Linux's
    `restart_syscall`, which `lx_unknown` hands to `lx_restart_syscall`;
    `rt_sigreturn` clears the record. No new C lines.
  - lxtest: 1 s sleeps stopped for 400 ms end at 1 s (1600 ms on main).
  - Backlog LX-3 closed.
  - Report: `docs/audit/2026-12-20-lx3-nanosleep-restart-report.md`.
- **Installing beside another system: `cosmo-install --free`** (2026-12-20,
  `install-free`):
  - `cosmo-install --free [--size SIZE] DISK` adds the ESP and the root to
    the disk's existing GPT in its largest free stretch, editing the two
    entry arrays in place (names and attributes kept, CRCs recomputed) and
    checking the edit parses to the old partitions and the two new ones;
    a failure puts the original table back. `--list` names each
    partition's type and each disk's free stretches.
  - The tables are `userland/system/install_table.cee` (the free plan,
    the list, the whole-disk build, the size parser) and the file copy
    `install_copy.cee`: the installer has fewer C lines than before.
  - `test_install_table` (host, 512- and 4096-byte sectors) and
    test-install's `alongside` stage (a Windows-like disk: entries and
    data byte for byte, the ESP the boot ESP, the disk boots alone).
  - Backlog USR-15 (shrinking a partition) and BOOT-12 (a boot entry)
    opened.
  - Report: `docs/audit/2026-12-20-install-free-report.md`.
- **USR-15: room beside Windows, `cosmo-shrink`** (2026-12-20, `ntfs-shrink`):
  - `cosmo-shrink --check|--size SIZE PARTITION` shrinks an NTFS volume in
    place without moving data (past its last cluster in use) and its GPT
    entry, so `cosmo-install --free` has room; it refuses BitLocker, a dirty
    volume, an unclean journal and a hibernated Windows. CeeSafe throughout:
    `cosmo-shrink.cee`, `ntfs_shrink.cee`, `install_table.cee`'s
    `install_shrink_plan`.
  - `test_ntfs_shrink` (mkntfs volumes: ntfsresize --check, files read
    back, each refusal); test-install's `alongside` stage from a disk with
    no free space; Windows' chkdsk clean on volumes Windows made and the
    same code shrank.
  - Backlog USR-15 closed.
  - Report: `docs/audit/2026-12-20-ntfs-shrink-report.md`.
- **BOOT-12: the loader's boot entry** (2026-12-20, `boot-entry`):
  - The UEFI loader, in boot services, gives each CosmoOS ESP on a fixed
    disk that no `Boot####` names an entry, `CosmoOS`, first in
    `BootOrder`. So the live stick registers the copy it installed beside
    Windows, and an installed copy started once from the firmware's menu
    registers itself. CeeSafe: `boot/uefi/boot_entry.cee` (the firmware
    calls, and the boot partition's GUID, moved from `main.c`) and
    `load_option.cee` (the bytes).
  - `test_load_option`; test-install's `alongside` stage with a firmware
    variable store (`QEMU_VARS`): the stick's loader adds the entry, and
    the disk alone starts from it.
  - Backlog BOOT-12 closed.
  - Report: `docs/audit/2026-12-20-boot-entry-report.md`.
- **rtl8168: Realtek gigabit Ethernet** (2026-12-22, `rtl8168`):
  - The module `rtl8168`, in CeeSafe on `alx`'s pattern, drives the PCI
    Express RTL8168/RTL8111 from the 8168B to the 8168H and FP, the 8411
    and Killer's E2600; the behaviour follows FreeBSD's and OpenBSD's `re`.
  - `test_rtl8168` runs the whole driver against a simulated chip.
  - Not run on real hardware: backlog DRV-24. Backlog DRV-23 (`alx`'s
    barrier on AArch64) opened.
  - Report: `docs/audit/2026-12-22-rtl8168-report.md`.
- **VFS-12: a file's length from a native program** (2026-12-22,
  `native-ftruncate`):
  - `SYS_ftruncate` (122): the handle must be open for writing; the rest is
    `vfs_ftruncate`, which the Linux personality's `ftruncate` and shared
    memory already called. ramfs and cosmofs keep what a file grew by as a
    hole. libc: `ftruncate`.
  - `trunctest` (CeeSafe, rc.test, `TRUNCTEST: PASS`): a file grown, cut
    and grown again, and the refusals.
  - Raised by CeeVM's fleet plan (F4): a VM's disk is made by setting its
    length.
  - Backlog VFS-12 opened and closed.
  - Report: `docs/audit/2026-12-22-native-ftruncate-report.md`.
- **VFS-13: file locks** (2026-12-22, `file-locks`):
  - `SYS_file_lock` (123) over `vfs_file_lock`: advisory locks on ranges of
    a regular file's bytes, shared or exclusive, waited for or not, with a
    test that changes nothing. The owner is the open file, so the last
    close gives the locks up and a dead process holds none.
  - One list under one leaf spinlock in `vfs_file.cee`; a waiter is woken
    by whatever gave a lock up. No deadlock detection, no order among
    waiters.
  - `locktest` (CeeSafe, rc.test, `LOCKTEST: PASS`): two open files and
    two processes on one file's bytes.
  - Raised by CeeVM's fleet plan (F4): its host agent, catalogue and
    running VMs each hold a lock file. The Linux personality's `flock`
    and `fcntl` locks are not laid on it yet (backlog USR-10).
  - Backlog VFS-13 opened and closed.
  - Report: `docs/audit/2026-12-22-file-locks-report.md`.
- **ceessh: an ssh server in CeeSafe, as a package** (2026-12-22, `ceessh`):
  - `ports/ceessh/`: `ceesshd` with its own SFTP server and key generator,
    built from the C that its `ceesafec` generates, as the optional package
    `ceessh`. dropbear stays the base system's server: ceessh has had no
    outside review.
  - `make test-ports`, step t.
  - Two defects of the Linux personality it met, both fixed: LX-30
    (`-ENOTSOCK`) and LX-31 (a `ppoll` mask that outlived its call).
  - Backlog LX-30 and LX-31 opened and closed; DRV-25 (NVMe under Ubuntu's
    QEMU) opened.
  - Report: `docs/audit/2026-12-22-ceessh-report.md`.
- **VIRT-14: a guest is told its TSC's rate** (2026-12-23,
  `vmm-cpuid-tsc`):
  - `cpuid.cee`: on an Intel host whose TSC runs at one rate (its
    invariant-TSC bit, or Hyper-V's statement) a guest's highest basic
    CPUID leaf is 0x15, and leaf 0x15 gives the rate CosmoOS keeps time
    by, as the local APIC timer's 1 GHz x EBX / EAX with EBX at most 4294
    (what Linux can multiply in 32 bits). Leaves 0xE to 0x14 are empty
    there. Nothing changes on any other host.
  - A Linux guest that a boot loader starts could not measure its TSC
    under a nested hypervisor and then waited for ever for a timer tick
    (CeeVM's cosmoengine under Hyper-V: Alpine's ISO).
  - `hv-guest-leaves` decides from the host's own leaves whether the
    guest must find leaf 0x15, and the guest checks it against the
    Hyper-V interface's frequency MSRs.
  - `tools/cpuid-tsc-probe.py`, under Hyper-V (QEMU's emulation is no
    such host): `--old` fails `hv-guest-leaves` for the missing leaf.
  - Backlog VIRT-14 opened and closed.
  - Report: `docs/audit/2026-12-23-cpuid-tsc-report.md`.
- **Main's failing checks** (2026-12-23, `fix-main-checks`):
  - Ten CI jobs failed on every push to main, for four causes. Two were
    defects:
  - PKG-12: `cosmo-upgrade` runs on the release it replaces, whose kernel
    takes at most 32 KiB a blkctl command (up to v1.1.3); `blkdevs.c` sent
    this build's 256 KiB. It sends at most 32 KiB now.
  - BOOT-13: the loader put a CosmoOS disk it newly met first in
    `BootOrder`. Its entry goes right behind the running copy's now.
  - The analyzer baseline has `alx.c`'s two `Box.create` reports and
    `tcp.c`'s `putKids`, each reviewed; the guide shows a partition's type
    and a listen queue of 128.
  - BUILD-14, met on the way: a first image from a fresh `out/` lacked
    `/boot/repo` with GNU make 4.3.
  - NET-31: two races of the self-test `net-accept-order` with itself.
  - TEST-29: `crc32c` reads its data eight bytes at a time; a byte at a
    time, the data and the table evicted each other from QEMU's TLB where
    their pages share a slot, on AArch64 debug boots.
  - `tools/upgrade-mirror-probe.py`, one case for each of PKG-12 and
    BOOT-13; `tools/accept-hold-probe.py` for NET-31;
    `tools/crc-slot-probe.py` for TEST-29.
  - Backlog PKG-12, BOOT-13, TEST-36 and BUILD-14 opened and closed,
    NET-31 and TEST-29 closed.
  - Report: `docs/audit/2026-12-23-main-checks-report.md`.
- **Linux file locks, FIONBIO and clock_getres** (2026-12-23,
  `linux-locks`):
  - `fcntl`'s record locks (the process's and the open file's) and `flock`
    over VFS-13's locks: `vfs_file_lock_as`, and `compat/linux/lxlock.cee`.
    `handle_close` names its table to the object's flush, which ends a
    process's locks on the file.
  - `FIONBIO`, `FIOCLEX`, `FIONCLEX`, `FIOASYNC` (no effect), `clock_getres`,
    and a second `listen`.
  - SQLite, Redis, nginx with its workers and Python's `asyncio` run, from
    Ubuntu's packages. `lxlock` (rc.linux), which passes on Linux too.
  - Backlog USR-10 closed; LX-32, LX-33 and LX-34 opened.
  - Report: `docs/audit/2026-12-23-linux-locks-report.md`.
- **ceessh 0.1.1** (2026-12-23, `ceessh-0.1.1`):
  - `ports/ceessh/`: the package goes from 0.1.0 to 0.1.1. A file that was
    open when `ceesshd` 0.1.0 was started stayed open in the programs of
    everyone who logged in.
  - `make test-ports`, step t, expects the new version.
  - Report: `docs/audit/2026-12-23-ceessh-0.1.1-report.md`.
- **A firmware that never comes back from a restart** (2026-12-23,
  `reset-stall`):
  - TEST-21: six CI and local runs failed where OVMF printed nothing after a
    reboot inside one QEMU. The multi-boot tests reset such a machine once
    more, as they did for a stall at launch, and keep its registers.
  - `tests/boot/firmware_stall.py`, `stall_diag.py`, `install_test.py`;
    `tools/restart-stall-probe.py`.
  - Backlog TEST-21 narrowed to the firmware's own cause.
  - Report: `docs/audit/2026-12-23-reset-stall-report.md`.
- **A self-test's count of threads** (2026-12-23, `thread-baseline`):
  - TEST-18: `sched-restore-loop` five times, and `mutex` once, waited for the
    machine's thread count to come back to one that included a thread the test
    before had joined and the reaper had not freed. The runner waits for the
    reaper before each test.
  - `tools/selftest-thread-baseline-probe.py`.
  - Backlog TEST-18 closed.
  - Report: `docs/audit/2026-12-23-thread-baseline-report.md`.
- **A program's own breakpoint on AArch64** (2026-12-23, `user-breakpoint`):
  - SEC-19: `brk` in a program reached `arch_trap_unhandled`, which panicked
    for every exception on AArch64. It is `SIGTRAP`, as `int3` is on x86-64.
  - The boot test's `trap` section runs on AArch64 too, and holds `ud` and
    `bp` on both; `tools/user-breakpoint-probe.py`.
  - Backlog SEC-19 opened and closed.
  - Report: `docs/audit/2026-12-23-user-breakpoint-report.md`.
- **A completion's drain against a disk's removal** (2026-12-23,
  `blk-remove-race`):
  - BLK-13: a completion gave the next waiting bio to the driver without
    raising `submitting`, so `blk_unregister` and `blk_reset` did not wait
    for it, and nor did they for the later steps of a flagged write. Every
    way into the driver goes through `enter` and `leave` now.
  - Three host tests that run the removal, or the reset, from inside the
    driver's submit; `tools/blk-drain-removal-probe.py`.
  - Backlog BLK-13 opened and closed.
  - Report: `docs/audit/2026-12-23-blk-drain-removal-report.md`.
- **The everyday Linux calls** (2026-12-23, `linux-calls`):
  - `sendfile`, `copy_file_range`, `preadv` and `pwritev` with their second
    forms, `fallocate`, `truncate`, `fadvise64`, `readahead`,
    `sync_file_range`, `syncfs` (`compat/linux/lxcopy.cee`).
  - Scheduling policies, `getcpu`, `membarrier`'s query, `mlock`,
    `personality`, `capget`, `capset`, `close_range`, the extended attribute
    calls (`lxmore.cee`); `waitid` and `wait4` for a process group,
    `rt_sigtimedwait`, `renameat2`, `faccessat2`, `prctl`'s names.
  - `access` checks permissions; `MADV_DONTNEED` gives pages back as zeros.
  - Native: `PROCESS_WAIT_NOEXIT`, `PROCESS_WAIT_KEEP`, a group in
    `process_wait_child`; `vfs_grow`, `vfs_rename_new`.
  - `lxcalls` (rc.linux), which passes on Linux too.
  - Backlog LX-35, LX-36 and LX-37 opened.
  - Report: `docs/audit/2026-12-23-linux-calls-report.md`.
- **Device files, `/proc/self/maps` and `/proc/sys`** (2026-12-23,
  `linux-devices`):
  - `/dev/random`, `/dev/urandom`, `/dev/full`, `/dev/shm`, `/dev/fd` and the
    standard descriptors' names (`kernel-services/vfs/devnodes.cee`);
    `vfs_reopen`.
  - `/proc/<pid>/maps`, `statm`, `comm` and `mounts`, and `/proc/sys`
    (`kernel-services/filesystem/procfs/procmore.cee`), which revises P2.
  - `lxdev` (rc.linux), which passes on Linux too.
  - Backlog USR-7 closed; LX-38 opened.
  - Report: `docs/audit/2026-12-23-linux-devices-report.md`.
- **Every program at a random address** (2026-12-24, `program-slide`):
  - Native programs, BusyBox and the ports are static position-independent images;
    `crt0.S` relocates the native ones and makes their relocated constants read-only.
  - `make test-security`, stage `aslr`.
  - Backlog SEC-5 closed.
  - Report: `docs/audit/2026-12-24-program-slide-report.md`.
- **A spawn request is read once** (2026-12-24, `spawn-once`):
  - `SYS_spawn` copies the fields its flags ask for after the first ones, and not those again.
  - `test_spawn_request`; `tools/spawn-request-probe.py`.
  - Backlog SEC-14 closed.
  - Report: `docs/audit/2026-12-24-spawn-once-report.md`.
- **Signals and domains** (2026-12-24, `domain-signals`):
  - A Linux program confined to a process domain finds no process outside it to signal, as
    a native one already did: `ESRCH`.
  - init's domain check asks both ABIs; `tools/domain-signals-probe.py`.
  - Backlog SEC-21. Report: `docs/audit/2026-12-24-domain-signals-report.md`.
- **Names before modes** (2026-12-24, `exists-first`):
  - Making a name that is there is `EEXIST` whoever asks, and taking one away that is not
    is `ENOENT`, before the directory's mode is looked at, as on Linux: `mkdir -p` works
    for ordinary users.
  - `lxcalls`, part `others`; `test_vfs`; `tools/exists-first-probe.py`.
  - Backlog VFS-16. Report: `docs/audit/2026-12-24-exists-first-report.md`.
- **The boot that stopped in the firmware** (2026-12-24, `firmware-rng`):
  - The loader asks for random numbers with the firmware's timers held off:
    one that asked too, in the middle, left edk2's driver waiting for ever.
    Thirteen sightings since October, in any test.
  - `tools/firmware-rng-probe.py`, on both architectures.
  - Backlog BOOT-16. Report: `docs/audit/2026-12-24-firmware-rng-report.md`.
- **An exit is told after its handles are closed** (2026-12-24, `exit-handles`):
  - `process_last_thread_gone` closes the handle table before `EXITED` is published
    (P40). A parent could collect a child whose locks, ports and pipes were still held.
  - `exit-space-order`; `tools/exit-handles-probe.py`.
  - Report: `docs/audit/2026-12-24-exit-handles-report.md`.
- **A guest's `WFI` that does not wait** (2026-12-24, `wfi-guests`):
  - Four AArch64 test guests and the boot's self-check go back to their `WFI`: one
    that finds an interrupt pending does nothing and does not exit.
  - `tools/wfi-guest-probe.py`.
  - Backlog VIRT-10 closed; two entries of `flakes.md` explained.
  - Report: `docs/audit/2026-12-24-wfi-guests-report.md`.
- **Short names that a listing lost** (2026-12-23, `short-names`):
  - `getdents64` counts the entries in the records that the caller will have
    (`file_readdir_as`); it read more short names than fitted, and dropped them.
  - A listing of `/proc` that fills its reader's buffer goes on; it came out empty.
  - `lxcalls`, part `list`; `tools/short-names-probe.py`.
  - Backlog LX-43 and LX-44, filed and closed.
  - Report: `docs/audit/2026-12-23-short-names-report.md`.
- **Sequence numbers in two self-tests** (2026-12-23, `tcp-test-wrap`):
  - NET-33: `net-tcp-rfc5961` and `net-icmp-limit` did plain sums with TCP's
    sequence numbers, which begin at random and wrap. About one boot in 40,000
    stopped there; one of GitHub's did.
  - `tools/tcp-test-wrap-probe.py`.
  - Backlog NET-33 opened and closed.
  - Report: `docs/audit/2026-12-23-tcp-test-wrap-report.md`.
- **Large programs, and limits by the memory there is** (2026-12-23,
  `program-size`):
  - Exec and spawn read a program's headers and notes, and no longer the
    whole file (`kernel/process/execread.cee`): no more 16 MiB at most.
  - The first process's limits follow the memory
    (`kernel/process/limits.cee`): no bound on addresses, three quarters of
    the memory, a process for every 256 KiB; 1,024 open files, which a
    process may raise itself to 65,536 on a machine of 4 GiB.
  - A handle table of up to 65,536 slots, and a search that starts at the
    lowest that may be free.
  - `lxbig` (rc.linux), which passes on Linux too.
  - Backlog MEM-11 closed.
  - Report: `docs/audit/2026-12-23-program-size-report.md`.
- **What a server needs beside its programs** (2026-12-23,
  `server-housekeeping`):
  - The wall clock can be steered as Linux's is: `kernel/timer/wallclock.cee`
    (moved out of `timer.c`), `adjtimex` and `clock_adjtime`. BusyBox's
    `ntpd` runs as a daemon, with a service definition to copy.
  - The system log is kept: `syslogd` (CeeSafe, was C) writes
    `/var/log/messages`, turned over at a megabyte, and `klogd` sends it the
    kernel's messages.
  - Scheduled jobs (`crond`, `crontab`) and accounts (`adduser`, `addgroup`,
    `deluser`, `delgroup`), all BusyBox's.
  - `test_wallclock.c`, `test_syslogd.c`, `lxcalls: clock`, and stages j and
    l of `make test-net-login`; a guide page, `accounts.md`.
  - Backlog LX-17, USR-2 and USR-3 closed, USR-5 narrowed.
  - Report: `docs/audit/2026-12-23-server-housekeeping-report.md`.
- **Timers of a program's own, and watching files** (2026-12-23,
  `linux-events`):
  - `timer_create`, `timer_settime`, `timer_gettime`, `timer_getoverrun` and
    `timer_delete` (`kernel/process/ptimer.cee`, `lxptimer.cee`), on the wall
    clock, the monotonic one and CPU time, with a signal to the process or to
    one thread; and the CPU-time clocks by a process's or a thread's id.
  - `inotify` (`kernel-services/vfs/notify.cee`, `lxinotify.cee`): Linux's
    events in Linux's order.
  - `lxtimer` and `lxwatch` (rc.linux), which pass on Linux too. The ports
    test's probe calls `splice` now, which is still missing.
  - Backlog LX-28, LX-36 and LX-37 closed.
  - Report: `docs/audit/2026-12-23-linux-events-report.md`.
- **Power off on x86-64** (2026-12-23, `power-off`):
  - `poweroff`, and `exit` from a boot without a login, turn a PC off through
    ACPI's soft-off state. The machine used to halt and stay on.
  - `drivers/acpi/acpi_sleep.cee` reads the control registers from the FADT
    and `\_S5` from the DSDT, or an SSDT, without an AML interpreter: it is a
    package of constants. `kernel/arch/x86_64/poweroff.cee` writes them.
  - `make test-platforms` on x86-64: `acpi-exit`, `acpi-poweroff`.
  - DRV-4 narrowed: what is left of it for power off is `\_PTS`.
  - Report: `docs/audit/2026-12-23-power-off-report.md`.
- **TCP over distance and loss** (2026-12-23, `tcp-windows`):
  - Window scaling (RFC 7323), and rings that grow from 64 KiB to 4 MiB in
    blocks under a bound for all of them (`tcp_ring.cee`).
  - Selective acknowledgement (RFC 2018) and recovery by it (RFC 6675;
    RFC 6582 with a peer that has none), `tcp_ranges.cee`; reassembly in the
    receive ring instead of held packets.
  - Ten segments to begin with, a window that grows only when it is the
    limit, limited transmit, no timing of what was sent twice.
  - `test_tcp_link` (host): transfers over simulated links;
    `tools/tcp-linux-peer.py`: the same stack against Linux's.
  - Backlog NET-8 narrowed to what is left.
  - Report: `docs/audit/2026-12-23-tcp-windows-report.md`.
- **Routes by hand and from a lease** (2026-12-23, `net-routes`):
  - 32 routes added to the interfaces' own, the longest prefix first;
    `route add/del` (`SIOCADDRT`, `SIOCDELRT`), listed by `route -n` and
    `ip r`.
  - Neighbours set by hand that neither age nor yield: `arp -s/-d`
    (`SIOCSARP`, `SIOCDARP`, `SIOCGARP`).
  - The DHCP client asks for classless static routes (option 121, RFC 3442)
    and keeps those of the lease it holds.
  - `netcfg` rewritten in CeeSafe; as a service it rewrites
    `/etc/resolv.conf` when a renewed lease names other servers.
  - Backlog NET-12 closed, NET-13 narrowed.
  - Report: `docs/audit/2026-12-23-net-routes-report.md`.
- **The long run** (2026-12-23, `soak-test`; roadmap 1.3 K3):
  - `make test-soak`: an installed system does files, programs, packages,
    downloads, logins and BusyBox's test suite for `SOAK_MINUTES`, with
    lockdep on, and may keep no memory and no process.
  - `test_soak_verdict` (host) checks the arithmetic of what counts as kept.
  - The 72 hours of K3's acceptance are not run yet.
  - Report: `docs/audit/2026-12-23-soak-test-report.md`.
- **Long files written at one speed** (2026-12-23, `large-writes`):
  - A write-back changes one block of the file's map instead of reading and
    storing all of it (`cosmofs_data.cee`: `placeOf`, `setExtentInBlock`).
  - `test_cfsdata`, "a long file"; `DATA_BENCH=1` times it.
  - Backlog CFS-36 closed.
  - Report: `docs/audit/2026-12-23-large-writes-report.md`.
- **IPv4 fragments** (2026-12-23, `ip-fragments`):
  - `ipfrag.cee` puts datagrams together before the firewall, NAT and the
    transports see them: sixteen at a time, 64 fragments each, thirty
    seconds, overlaps refused.
  - `ipv4_output` cuts what a link or a learnt path cannot take whole, TCP
    apart; a neighbour being resolved keeps every fragment.
  - A DF datagram too long for the next link is answered with its MTU.
  - `test_ipv4` "fragments" (host), `net-fragments` (in the kernel).
  - Backlog NET-9 narrowed to an interface's MTU and address.
  - Report: `docs/audit/2026-12-23-ip-fragments-report.md`.
- **tmux, SQLite and Valkey as packages** (2026-12-23, `server-packages`):
  - `ports/tmux` with `ports/libevent`, `ports/sqlite`, `ports/valkey`:
    cross-built and static like the others, in the ports repository.
  - Valkey comes with a service that keeps no privilege.
  - `make test-ports`, steps q, v and u: a database two processes use, a
    server across a restart, a session found again from a second connection.
  - Report: `docs/audit/2026-12-23-server-packages-report.md`.
- **An interface's MTU** (2026-12-23, `interface-mtu`):
  - `netif_set_mtu`: from 576 to what the device registered with, by
    `SIOCSIFMTU` (`ifconfig`) and by the DHCP lease (option 26).
  - TCP takes a connection's MSS from its route's interface, IPv6 too, and
    cuts an open connection's segments anew when the MTU is lowered under it.
  - `test_tcp_link` "tcp-link-mtu", `test_dhcp` "dhcp mtu" (host),
    `make test-net-login` step g.
  - Backlog NET-9 narrowed to the hardware address.
  - Report: `docs/audit/2026-12-23-interface-mtu-report.md`.
- **OpenSSL and Python as packages** (2026-12-23, `python-package`):
  - `ports/openssl` (3.5.10) and `ports/python` (3.14.8, static, every
    extension module built in, the library compiled ahead of time).
  - `make test-ports`, steps o and y (`tests/pyport/check.py`).
  - Report: `docs/audit/2026-12-23-python-package-report.md`.
- **The audit log** (2026-12-23, `audit-log`):
  - `kernel/process/audit.cee`: what a privilege was used for or refused, a
    change of uid and a refused signal, in a ring of its own, bounded against
    floods; `/dev/audit` gives it to root.
  - `klogd` keeps it in `/var/log/audit`.
  - `test_audit` (host), `test_syslogd` "syslogd -k", `make test-net-login`
    step l.
  - Backlog SEC-2 closed.
  - Report: `docs/audit/2026-12-23-audit-log-report.md`.
- **USB sticks and memory cards** (2026-12-23, `fat-files`):
  - `kernel-services/filesystem/fat/fat.cee`: FAT12, FAT16 and FAT32 with
    long names, read only, as `vfat`.
  - `kernel/block/mbr.cee`: the partition table a stick has; a stick plugged
    in while the system runs has its partitions at once.
  - `/proc/filesystems`, so `mount /dev/sda1 /media` finds the type.
  - `test_fat`, `test_mbr` (host), `fuzz_fat`, `make test-net-login` step m.
  - Backlog BLK-5 closed.
  - Report: `docs/audit/2026-12-23-fat-files-report.md`.
- **The firewall judges IPv6** (2026-12-23, `ipv6-firewall`):
  - NET-5: every chain looked at IPv4 only, so the host's default of `DROP`
    left its IPv6 listeners open, to a guest too. The three chains that apply
    judge IPv6 now, a rule without an address judges both families, and the
    host's rules may have IPv6 ones (netctl version 9).
  - `vmctl port-forward`, `filter` and `flows` are CeeSafe
    (`userland/system/vmnet.cee`).
  - `test_fw` "fw ipv6", `test_ipv6` "ipv6 chains", `test_tap` "tapctl ipv6",
    `test_vmnet` (host), `net-firewall6`, `tools/ipv6-firewall-probe.py`.
  - Backlog NET-5 closed.
  - Report: `docs/audit/2026-12-23-ipv6-firewall-report.md`.
- **IPv6's errors and sizes** (2026-12-23, `ipv6-errors`):
  - `kernel-services/network/icmp6.cee` (new): the errors the host sends and
    the ones it is sent, and path MTU discovery.
  - `ipv6.cee` reads extension headers, puts fragments together (with
    `ipfrag.cee`, now both families') and cuts long datagrams.
  - `test_ipv6` "ipv6 headers", "ipv6 errors", "ipv6 path mtu" and "ipv6
    fragments", `test_udp` (host), `net-icmp6`,
    `tools/ipv6-errors-probe.py`.
  - The first part of backlog NET-10.
  - Report: `docs/audit/2026-12-23-ipv6-errors-report.md`.
- **IPv6 addresses, routes and routers** (2026-12-23, `ipv6-addresses`):
  - `kernel-services/network/addr6.cee` (new): addresses from routers or by
    hand, each asked about first, routes by the longest prefix, the router, the
    link's MTU and the name servers.
  - netctl version 10: `COSMO_NETCTL_IP6_SET` and the snapshot's IPv6 network
    section. `ip` is CeeSafe (`userland/system/ip.cee`), shows all of it and
    changes it; `netcfg` writes routers' name servers; `/proc/net/ipv6_route`.
  - `test_addr6`, `test_ip` (host), `net-addr6`, `make test-net-login` step n,
    `tools/ipv6-addresses-probe.py`.
  - A connected datagram socket says the address it sends from, and has a port
    (`udp_connect`, `udp_local`), so a name's addresses are tried in RFC 6724's
    order; `tools/udp-name-probe.py`.
  - Backlog NET-10 closed; NET-32 opened.
  - Report: `docs/audit/2026-12-23-ipv6-addresses-report.md`.
- **A random address for the kernel** (2026-12-23, `kernel-slide`):
  - `boot/uefi/elf.cee`, the loader's reader of the kernel's file, in CeeSafe:
    it runs the kernel at one of about 16,300 addresses, picked at each boot
    with `random.cee`. `kaslr=off` turns it off.
  - `scripts/kernel-slide.py` lists the addresses in the image and proves the
    list at every link.
  - `test_kernel_elf` (host), `fuzz_kernel_elf`, `make test-security`'s
    `kaslr` stage.
  - Backlog BOOT-1 closed; BOOT-14 opened.
  - Report: `docs/audit/2026-12-23-kernel-slide-report.md`.
- **Filters a Linux program puts on its own calls** (2026-12-23,
  `linux-seccomp`):
  - `kernel/syscall/seccomp.cee` (new): `seccomp(2)` and `prctl`'s two, with
    Linux's checks, answers, TSYNC and strict mode; the dispatcher asks it
    first about every call.
  - `lxseccomp` (Linux too), `test_seccomp` (host), `fuzz_seccomp`.
  - Roadmap 2.0 SE2's filter; backlog LX-39 opened.
  - Report: `docs/audit/2026-12-23-linux-seccomp-report.md`.
- **Tracing: ptrace** (2026-12-23, `linux-ptrace`):
  - `kernel/process/ptrace.cee` (new): a thread stops itself for its tracer,
    at calls, signals, forks, execs and its end, and does what the tracer asks
    of its memory; `compat/linux/lxptrace.cee` (new) has Linux's requests,
    `process_vm_readv` and `process_vm_writev`.
  - x86-64: a single step's `#DB` from user mode takes the common trap path.
  - `kernel/io/eventfd.cee`: ported from C.
  - A stop signal that was blocked when it came stopped nothing and ended the
    process when it was unblocked; it stops it.
  - `lxtrace` (Linux too).
  - Backlog LX-40 and LX-41 opened.
  - Report: `docs/audit/2026-12-23-linux-ptrace-report.md`.
- **Hyper-V's network adapter** (2026-12-23, `hyperv-nic`):
  - `drivers/vmbus/netvsc.cee` (new): NVS and RNDIS over a VMBus channel,
    64 transmit slots, one receive buffer, the link; `eth0` with DHCP, as any
    NIC.
  - `drivers/vmbus/vmbus.cee`: channels apart from the disks that use them,
    of any ring size, and GPADLs of more than 26 pages.
  - `test_vmbus` (host): both files against a simulated Hyper-V, the disks'
    driver for the first time. `tools/hyperv-vmbus-test.sh` checks the
    adapter on a real one.
  - Backlog DRV-22 closed; DRV-26 and DRV-27 opened.
  - Report: `docs/audit/2026-12-23-hyperv-nic-report.md`.
- **What the kernel does about speculative execution** (2026-12-23,
  `cpu-mitigations`):
  - `kernel/arch/<arch>/spec.cee` (new): decides from CPUID and the
    architectural capabilities, or the identification registers and the
    firmware, what to turn on, and names at boot what stays open. The hardening
    lines moved there from `cpu.c`.
  - `kernel/arch/<arch>/spec_ops.S` (new): the return-stack refill, `VERW`,
    `arch_index_nospec`, the firmware calls.
  - x86-64: retpolines (`scripts/check-retpoline.sh`), fenced entries and
    zeroed registers, `VERW` on the ways out, IBPB between programs, inverted
    addresses in entries without access.
  - AArch64: the branch-history sequence at each entry from EL0.
  - `docs/kernel/security/speculation.md` (new): the assumptions and the
    policy. Backlog SEC-8 closed; SEC-16, SEC-17 and SEC-18 opened.
  - Report: `docs/audit/2026-12-23-cpu-mitigations-report.md`.
- **What one socket call asks, and how long it waits** (2026-12-23,
  `linux-sockets`):
  - `kernel-services/network/socket.cee`: `ksock_send` and `ksock_recv` with a
    call's own flags; `SO_RCVTIMEO`, `SO_SNDTIMEO`, `SO_BROADCAST`, and an
    `SO_LINGER` that waits. `tcp_peek`, `tcp_all_acked`, `mbufq_peek`.
  - `MSG_PEEK` took the bytes, `MSG_DONTWAIT` waited, and a receive into no
    room spun while bytes waited; all three on TCP or UDP alone.
  - Linux: `MSG_WAITALL`, `MSG_TRUNC`, `sendmmsg`, `recvmmsg`. The C library's
    `send` and `recv` pass their flags on.
  - `kernel/io/poll.cee`: ported from C.
  - `lxmsg` (Linux too); `tools/lx-msg-flags-probe.py`.
  - Backlog LX-26 and VFS-8 closed by earlier units; LX-8 and LX-9 narrowed.
  - Report: `docs/audit/2026-12-23-linux-sockets-report.md`.
- **IPv6 sockets that serve IPv4, and shared ports** (2026-12-23,
  `dual-stack`):
  - `kernel-services/network/inet.cee`: the rules for who holds a port and who
    gets what arrives for it; `tcp.cee`, `udp.cee` and NAT go by them.
  - `socket.cee`: `IPV6_V6ONLY` 0, `SO_REUSEPORT`, a datagram socket's
    `SO_REUSEADDR`; addresses `::ffff:a.b.c.d` at its edge. Linux's IPv6
    sockets start dual.
  - A listener's port is free again while its old connections live.
  - `kernel/security/blake2b.cee`: ported from C.
  - Report: `docs/audit/2026-12-23-dual-stack-report.md`.
- **What a socket's packets carry, and how much waits for a datagram socket**
  (2026-12-23, `socket-options`):
  - `IP_TTL`, `IP_TOS`, `IPV6_UNICAST_HOPS` and `IPV6_TCLASS` (`inet.cee`,
    `struct net_use`), marked on each packet and written by IPv4's and IPv6's
    output, in every fragment; a forwarded datagram keeps its TOS.
  - `SO_RCVBUF` and `SO_SNDBUF` of a datagram or raw socket. A UDP socket's
    queue is bounded by the memory it holds, no more by 64 datagrams
    (`mbufq_bound`).
  - `kernel/memory/bootmem.cee`: ported from C.
  - Backlog LX-8 closed.
  - Report: `docs/audit/2026-12-23-socket-options-report.md`.
- **A program's threads and memory by name, and long listings of /proc**
  (2026-12-23, `proc-tasks`):
  - `/proc/<pid>/task` and `/proc/thread-self`; a thread's `stat`, `status` and
    `comm`, which its process may write; `/proc/<pid>/mem`.
  - A listing of `/proc` has every process: it stopped at 256, and passed over
    one for each that ended while it was read.
  - `personality(ADDR_NO_RANDOMIZE)` (`struct process.fixed_layout`).
  - Backlog LX-41 closed.
  - Report: `docs/audit/2026-12-23-proc-tasks-report.md`.
- **Programs below 4 MiB** (2026-12-23, `low-programs`):
  - The user window starts at 64 KiB (`VM_USER_LO`), as Linux's: a program that
    clang and lld link by themselves runs.
  - Report: `docs/audit/2026-12-23-low-programs-report.md`.
- **Code that a program writes as it runs** (2026-12-23, `linux-jit`):
  - A Linux program may ask for memory that is writable and executable. Each
    page is one or the other by turns, so the hardware's rule has no exception
    (`kernel/memory/turn.cee`, memory M53). Native programs are refused, as before.
  - Node runs; a library with text relocations loads.
  - Backlog LX-42, filed and closed.
  - Report: `docs/audit/2026-12-23-linux-jit-report.md`.
- **Netlink** (2026-12-23, `netlink`):
  - `AF_NETLINK` with `NETLINK_ROUTE` for Linux programs: interfaces, addresses,
    routes and neighbours read and changed, and changes told to who listens
    (`kernel-services/network/netlink.cee`, `rtnetlink.cee`, network N35).
  - `test_netlink`; `lxnetlink` in every boot.
  - Backlog LX-7 closed.
  - Report: `docs/audit/2026-12-23-netlink-report.md`.
- **/sys** (2026-12-23, `sysfs`):
  - `kernel-services/filesystem/sysfs/sysfs.cee`: processors, one memory node,
    network interfaces, disks and partitions and PCI devices at Linux's paths,
    read-only; `/etc/rc` mounts it.
  - `test_sysfs`; `lxsysfs` in every boot.
  - Backlog LX-38 closed.
  - Report: `docs/audit/2026-12-23-sysfs-report.md`.
- **What came with a datagram, and what became of one** (2026-12-23, `packet-info`):
  - `IP_PKTINFO`, `IP_RECVTTL`, `IP_RECVTOS`, `IP_RECVERR` and `MSG_ERRQUEUE`,
    `IP_MTU_DISCOVER`, `IP_MTU`, `SO_TIMESTAMP` and IPv6's of each, and one
    message's own source, limit and class (`netinfo.cee`, `lxcmsg.cee`, network
    N36). Programs with glibc resolve names.
  - A router's "too large" about a UDP datagram is heard over IPv4 too.
  - `test_udp`, `test_socket`, `test_ipv4`, `test_ipv6`; `lxdgram` in every boot.
  - Backlog NET-34, filed and closed; NET-35 opened.
  - Report: `docs/audit/2026-12-23-packet-info-report.md`.
- **The native C library's mathematics** (2026-12-23, `math-library`):
  - `<math.h>` for `double` and `float` (`math.cee`), the nearest double or rarely
    the next, and the same bits on both processors (libc L11); `EDOM`.
  - `strtod`, `strtof`, `atof`, `%a`, and `%f`, `%e` and `%g` with every digit
    right (`fpconv.cee`); CeeSafe's runtime is part of `libc.a`.
  - `test_math`; `mathtest` in every boot; `tools/libm-tables.py`.
  - Backlog USR-16 opened.
  - Report: `docs/audit/2026-12-23-math-library-report.md`.
- **VMware's network adapter** (2026-12-23, `vmxnet3`):
  - `drivers/network/vmxnet3.cee`, the module `vmxnet3`: one queue each way,
    transport checksums both ways, a restart after what the device reports.
  - `test_vmxnet3`; `QEMU_NIC=vmxnet3` boots with that adapter alone.
  - Backlog DRV-28 opened.
  - Report: `docs/audit/2026-12-23-vmxnet3-report.md`.
- **Intel's server and 2.5-gigabit adapters** (2026-12-23, `igb`):
  - `drivers/network/igb.cee`, the module `igb`: the 82576, 82580, I350, I210,
    I211, I225 and I226 with a twisted-pair port, one queue each way,
    transport checksums both ways.
  - `test_igb`; `QEMU_NIC=igb` boots with an 82576 alone.
  - Backlog DRV-29 opened.
  - Report: `docs/audit/2026-12-23-igb-report.md`.
- **Swap** (2026-12-23, `swap`):
  - `kernel/memory/swap.cee` and `spacelook.cee`: a program's anonymous memory
    goes to disks and partitions in Linux's swap format, by `swapd` as frames run
    low or when a program asks (`MADV_PAGEOUT`), encrypted with ChaCha20 under a key
    that only memory has (memory M54-M56).
  - `swapon`, `swapoff`, `mlock` that holds, `/proc/swaps`, and swap in
    `/proc/meminfo`, `status` and `sysinfo`.
  - `test_swap`; `lxswap` in every boot; `tools/swap-probe.py`.
  - Backlog MEM-10 closed; MEM-14 opened.
  - Report: `docs/audit/2026-12-23-swap-report.md`.
- **Disks as files** (2026-12-23, `disk-nodes`):
  - `/dev/vda` and the rest (`disknodes.cee`): block devices for `stat`, read and
    written at any place, `BLK*` requests, numbers that `/sys` and
    `/proc/partitions` share.
  - BusyBox's `mkswap`, `swapon`, `swapoff` and `blockdev`; `/etc/fstab`'s lines of
    type `swap` at boot.
  - `test_disknodes`; `lxdisk` in every boot.
  - Backlog VFS-7 and MEM-14 narrowed.
  - Report: `docs/audit/2026-12-23-disk-nodes-report.md`.
- **Linux's disks, read** (2026-12-23, `ext-files`):
  - `ext4`, `ext3` and `ext2` (`ext.cee`): read only, with a journal that was left
    unfinished read from where it lies, and nothing written
    (`docs/kernel-services/filesystem/ext/`).
  - `test_ext` over volumes that e2fsprogs made, kept packed in the tree; `fuzz_ext`;
    `lxext` in every boot.
  - Backlog VFS-14 opened.
  - Report: `docs/audit/2026-12-23-ext-files-report.md`.
- **Short names that a listing lost** (2026-12-23, `short-names`):
  - `getdents64` counts the entries in the records that the caller will have
    (`file_readdir_as`); it read more short names than fitted, and dropped them.
  - `lxcalls`, part `list`; `tools/short-names-probe.py`.
  - Backlog LX-43, filed and closed.
- **Short names that a listing lost** (2026-12-23, `short-names`):
  - `getdents64` counts the entries in the records that the caller will have
    (`file_readdir_as`); it read more short names than fitted, and dropped them.
  - A listing of `/proc` that fills its reader's buffer goes on; it came out empty.
  - `lxcalls`, part `list`; `tools/short-names-probe.py`.
  - Backlog LX-43 and LX-44, filed and closed.
  - Report: `docs/audit/2026-12-23-short-names-report.md`.
- **exFAT, read** (2026-12-23, `exfat-files`):
  - `exfat` in `fat.cee`: read only. A directory's `..`, for FAT too, is the one it
    was found in and no longer what the volume says.
  - `test_fat` over two volumes that `exfat_images.py` writes; `fuzz_fat`; `lxext`,
    part `card`.
  - Backlog VFS-14 narrowed.
  - Report: `docs/audit/2026-12-23-exfat-files-report.md`.
- **USB network adapters** (2026-12-23, `usb-ether`):
  - `drivers/usb/usb_ether.cee`, the module `usb_ether`: adapters of the standard
    class, CDC Ethernet, as `ethN`; the first USB class driver in CeeSafe, on
    `drivers/ceesafe/usb.cee`.
  - The core chooses a configuration that starts with a standard class
    (`usb_config.cee`, out of `usb.c`) and records an interface's setting that has
    endpoints.
  - `test_usb_ether`; `QEMU_NIC=usb` boots with that adapter alone.
  - Backlog DRV-30 opened.
  - Report: `docs/audit/2026-12-23-usb-ether-report.md`.
- **rtl8125: Realtek 2.5-gigabit Ethernet** (2026-12-23, `rtl8125`):
  - The module `rtl8125`, in CeeSafe on `rtl8168`'s pattern, from OpenBSD's
    `rge(4)`: the RTL8125A, B, BP and D, without firmware patches.
  - `test_rtl8125` runs the whole driver against a simulated chip and pins what it
    writes to set each revision up.
  - Backlog DRV-31 opened.
  - Report: `docs/audit/2026-12-23-rtl8125-report.md`.
- **ena: Amazon's Elastic Network Adapter** (2026-12-24, `ena`):
  - The module `ena`, in CeeSafe, from FreeBSD's `ena(4)`: one queue each way,
    commands and events by polling, and a restart that is tried until it works.
  - `test_ena` runs the whole driver against a simulated device.
  - Backlog DRV-32 opened.
  - Report: `docs/audit/2026-12-24-ena-report.md`.
- **gve: Google's virtual network adapter** (2026-12-24, `gve`):
  - The module `gve`, in CeeSafe, from FreeBSD's `gve(4)`: its three queue
    formats, one queue each way, and a restart that is tried until it works.
  - `test_gve` runs the whole driver against a simulated device, each test with
    each format.
  - Backlog DRV-33 opened.
  - Report: `docs/audit/2026-12-24-gve-report.md`.
- **smbios: which machine this is** (2026-12-24, `smbios`):
  - `drivers/acpi/smbios.cee` reads the firmware's SMBIOS tables at boot;
    `/sys/class/dmi/id` and `/sys/firmware/dmi/tables` have them.
  - `test_smbios`, `fuzz_smbios`, `lxsysfs`'s `dmi`.
  - Report: `docs/audit/2026-12-24-smbios-report.md`.
- **A cloud's own settings at first boot** (2026-12-24, `cloud-metadata`):
  - `cosmo-seed` asks the settings service of Amazon, Google, DigitalOcean or OpenStack
    for the SSH keys, the host name and user-data, on a machine whose firmware says that
    it is there (`userland/system/metadata.cee`).
  - `test_metadata`; `make test-cloud` has the stages `amazon`, `google` and `silent`.
  - Report: `docs/audit/2026-12-24-cloud-metadata-report.md`.
- **virtio_scsi: SCSI disks of a virtual machine** (2026-12-24, `virtio-scsi`):
  - The module `virtio_scsi`, in CeeSafe: the disks and CD-ROMs of a virtio SCSI host
    (Google Cloud, Proxmox), also those attached or detached while the machine runs.
  - `test_virtio_scsi`; `make test-cloud`'s stage `google` has its root on such a disk.
  - Backlog DRV-34 opened.
  - Report: `docs/audit/2026-12-24-virtio-scsi-report.md`.
- **CDs, DVDs and images of them, read** (2026-12-24, `iso-files`):
  - `iso9660` (`iso.cee`): read only, with Rock Ridge's names, Joliet's or the plain
    ones (`docs/kernel-services/filesystem/iso/`); a disc drive on USB is a read-only
    disk.
  - `test_iso` over volumes that xorriso and genisoimage made, kept packed in the tree;
    `fuzz_ext`; `lxext`, "disc" and "drive".
  - Backlog VFS-15 and DRV-35 opened, VFS-14 narrowed.
  - Report: `docs/audit/2026-12-24-iso-files-report.md`.
- **GNU make as a package** (2026-12-24, `make-package`):
  - `ports/make` (4.4.1); `ar`, `ranlib` and `ld` in the base system, which are
    TinyCC's, and the applet `patch`; four patches to TinyCC, one of which keeps
    `/dev/null` a device.
  - `tests/makeport/check.sh`: make built from source on the system, and by itself
    again (`make test-selfhost`, stage `make`); a project and zlib with the package
    (`make test-ports`, step m). A part of roadmap 1.2's A2.
  - Report: `docs/audit/2026-12-24-make-package-report.md`.
- **Files as disks** (2026-12-24, `loop-devices`):
  - Loop devices (`loopdev.cee`): `/dev/loop-control`, `/dev/loop0` and on, by Linux's
    requests; `mount -o loop` and `losetup` are BusyBox's.
  - `test_loopdev`; `lxext`, "file"; `test-busybox`.
  - Backlog VFS-15 closed.
  - Report: `docs/audit/2026-12-24-loop-devices-report.md`.
- **ping over IPv6, and traceroute** (2026-12-24, `raw-sockets`):
  - Raw ICMPv6 sockets; `bind`, `connect`, `ICMP_FILTER` and `ICMP6_FILTER` for both
    families; BusyBox's `ping6`, `traceroute` and `traceroute6`.
  - `test_raw`, `test_socket`; `lxraw` in every boot; `test-busybox`.
  - Backlog NET-11 narrowed.
  - Report: `docs/audit/2026-12-24-raw-sockets-report.md`.
- **USB mice, and receivers with a keyboard and a mouse** (2026-12-24, `usb-mouse`):
  - `usb_hid` is in CeeSafe: every keyboard and mouse of a device, a mouse by its report
    descriptor, their reports to `/dev/input`; an endpoint that halts is cleared and asked
    again. Escape reaches the console.
  - `test_usb_hid`; the self-test `hid-mouse`, for which the harness moves a mouse.
  - Backlog DRV-36 and DRV-37 opened.
  - Report: `docs/audit/2026-12-24-usb-mouse-report.md`.
- **Page tables of their own for programs, against Meltdown** (2026-12-24, `page-isolation`):
  - On Intel processors without `RDCL_NO` a program runs with a top-level table that has
    the entries' pages of the kernel and nothing else (`pti.cee`, `x86/entry.inc`); GDT,
    TSS and entry stack are in one page of each CPU.
  - `test_spec`; the self-test `user-tables`; `make test-guard` on x86-64.
  - Backlog SEC-16 narrowed (Cortex-A75, Retbleed, SRSO), SEC-20 opened.
  - Report: `docs/audit/2026-12-24-page-isolation-report.md`.
- **The loader signed for UEFI Secure Boot** (2026-12-24, `secure-boot`):
  - `scripts/efisign.py` (keys, certificate, Authenticode, in the standard library); the
    build signs what it links; `\cosmo.cer`; `kernel.secure_boot`;
    `cosmo-upgrade` refuses a loader the firmware would not start.
  - `make test-security`, stage `secureboot`; `test_upgrade_parts`.
  - Backlog BOOT-2 closed, BOOT-15 opened.
  - Report: `docs/audit/2026-12-24-secure-boot-report.md`.
- **The machine's screen and keyboard as a terminal** (2026-12-24, `console-keys`):
  - The framebuffer console obeys the Linux console's sequences (`fbscreen.cee`), draws
    lines and a cursor; the keyboards send its keys (`contty.cee`); `TERM=linux`.
  - `test_conterm`, `test_usb_hid`; `fb-escapes`; `make test-display`, check g.
  - Backlog DRV-19 and DRV-36 closed.
  - Report: `docs/audit/2026-12-24-console-keys-report.md`.
- **Signals and domains** (2026-12-24, `domain-signals`):
  - A Linux program confined to a process domain finds no process outside it to signal, as
    a native one already did: `ESRCH`.
  - init's domain check asks both ABIs; `tools/domain-signals-probe.py`.
  - Backlog SEC-21. Report: `docs/audit/2026-12-24-domain-signals-report.md`.
- **The TPM 2.0** (2026-12-24, `tpm`):
  - `drivers/acpi/tpm.cee`: the FIFO and the command buffers, `/dev/tpm0` as Linux's.
  - `test_tpm`; `make test-tpm` with `swtpm`, which CI's image has now.
  - Backlog BOOT-3 and BOOT-9: a step.
  - Report: `docs/audit/2026-12-24-tpm-report.md`.
- **Measured boot** (2026-12-24, `measured-boot`):
  - `boot/uefi/boot_file.cee` reads the loader's files and has the firmware measure them
    into the TPM's registers 8 and 9; `/sys/class/tpm`; `mkmanifest.py registers`.
  - `make test-tpm`; `test_sysfs`; `test_tpm`.
  - Backlog BOOT-3 closed.
  - Report: `docs/audit/2026-12-24-measured-boot-report.md`.
- **Signals and threads that have ended** (2026-12-24, `dead-threads`):
  - A thread that has left takes no signal while it waits to be reaped (`leaving_locked`),
    so a signal that all the living threads block stays pending.
  - `tools/dead-threads-probe.py`.
  - Backlog LX-25. Report: `docs/audit/2026-12-24-dead-threads-report.md`.
- **The loader's lost lines** (2026-12-24, `loader-serial`):
  - The loader holds the firmware's timers off while it tests COM1, and leaves loopback
    whatever the test says: a timer took the byte, and every line of that boot's was lost.
  - `tools/loader-serial-probe.py`.
  - Backlog BOOT-17. Report: `docs/audit/2026-12-24-loader-serial-report.md`.
- **An encrypted root that the TPM unlocks** (2026-12-24, `tpm-unlock`):
  - `cosmo-tpm enroll`, `boot` (init's) and `renew` (`/etc/rc`'s); `userland/lib/tpm2.cee`.
  - A slot whose secret the chip gives only for the registers it knows, and only until init
    extends register 11, in every boot.
  - `make test-tpm-unlock`, with the live image as the thief.
  - Backlog BOOT-9 closed.
  - Report: `docs/audit/2026-12-24-tpm-unlock-report.md`.
- **Older systems** (2026-12-24, `boot-floor`):
  - A security version in each kernel's ELF note, and the lowest that may start in a
    firmware variable that only the loader reaches. It goes up behind a completed boot.
  - `boot/uefi/floor.cee`, `cosmo-done`, `espfile.cee`; `cosmo-upgrade`'s refusal; the module
    ABI's number.
  - `make test-floor`.
  - Backlog BOOT-5 closed.
  - Report: `docs/audit/2026-12-24-boot-floor-report.md`.
- **A container's own view** (2026-12-24, `container-view`):
  - Binds (`bind.cee`), a mount's place and options in each namespace, `pivot_root`,
    `MNT_DETACH`; process domains with numbers from 1 (`domain.cee`); System V shared
    memory by namespace; `/proc/PID/ns` (`nsfs.cee`), `unshare`, `setns` and `clone`'s
    `CLONE_NEW*` (`lxns.cee`).
  - `lxns`; `test_domain`, `test_vfs`, `test_mountns`, `test_procfs`.
  - Backlog SEC-10 and VFS-5 narrowed, SEC-22 and SEC-23 opened.
  - Report: `docs/audit/2026-12-24-container-view-report.md`.
- **A container's limits** (2026-12-24, `container-limits`):
  - Control groups (`cgroup.cee`): memory by the frame, with swap and an end for the
    largest; processor time by weight and by quota; the number of threads; stopping and
    ending all of a group.
  - Their files, Linux's `cgroup2` (`cgroupfs.cee`), on `/sys/fs/cgroup`;
    `/proc/PID/cgroup`; `CLONE_NEWCGROUP`.
  - `lxcgroup`; `test_cgroup`. An independent reading before the pull request found
    fourteen faults; they are fixed.
  - Backlog SEC-10 narrowed, SEC-24 opened.
  - Report: `docs/audit/2026-12-24-container-limits-report.md`.
- **A container's network** (2026-12-24, `container-network`):
  - Networks of their own (`netns.cee`), by the thread: interfaces, sockets, packets,
    routes, ports and firewalls each say which they belong to.
  - Pairs of interfaces and bridges (`netdev.cee`), made, moved, named and joined by
    netlink; `net.ipv4.ip_forward`; `CLONE_NEWNET`, `/proc/PID/ns/net`.
  - Interface names of 16 bytes: netctl version 11, module ABI 13.
  - `lxnet`; `test_netdev`, and every network host test. Read again on 2026-12-26 by
    somebody who had not written it: 14 findings.
  - Backlog SEC-10, SEC-23 and NET-17 narrowed.
  - Report: `docs/audit/2026-12-24-container-network-report.md`.
- **Overlays** (2026-12-24, `overlay-mounts`):
  - `overlay.cee`: `mount -t overlay`, the layers of an image shown as one
    tree and written in without changing them. A file is a vnode that stands
    for a layer's; what is about to change is copied up first (`vfs_lift`);
    whiteouts, and opaque directories, whose mark ramfs and cosmofs keep.
  - VFS-21: a rename, or a `mkdir`, that cannot tell whether the new name is
    taken says so. VFS-22: only the owner's `chown` takes set-id bits off.
    LX-49: a relative path to watch is one from the working directory.
  - `test_overlay` on the host, against a plain tree; `lxns` part `overlays`;
    `cosmofs-ops`.
  - Backlog VFS-5 narrowed.
  - Report: `docs/audit/2026-12-24-overlay-mounts-report.md`.
- **A thread's own view** (2026-12-24, `thread-views`):
  - `view.cee`: the mount namespace, the root and the working directory of a
    process, and of a thread that asked for its own. `chdir`, `chroot` and
    what reads them moved there from `process.c`.
  - `unshare(CLONE_NEWNS)` and `unshare(CLONE_FS)` in a program with more
    than one thread, for that thread alone. `umask` is part of a view.
  - A thread that ends lets go of its view first, and has none in `/proc`.
  - `lxns` part `threads`.
  - Backlog SEC-23 narrowed.
  - Report: `docs/audit/2026-12-24-thread-views-report.md`.
- **What a container's root keeps** (2026-12-24, `container-rights`):
  - `cred.cee`, "Parts": a privilege is a set of Linux's capabilities, and a
    process may keep some of them. `CRED_CAP(n)` asks for one. Invariant S21.
  - `prctl`'s bounding set, child subreaper and parent-death signal;
    `O_PATH`; `execveat`; the capabilities in `/proc/PID/status`, `uid_map`,
    `gid_map` and `setgroups`.
  - `lxpriv` (new), `test_cred`.
  - Backlog LX-27 closed.
  - Report: `docs/audit/2026-12-24-container-rights-report.md`.
- **A container's devices, terminals and programs** (2026-12-24, `container-devices`):
  - Which devices a control group may open and make: `bpf(2)`'s device
    programs, checked and run by `kernel/process/devfilter.cee`. Invariant
    C6.
  - Devices of bytes have Linux's numbers (`kernel-services/vfs/devnum.cee`)
    and `mknod` makes a node for one on a ramfs.
  - `devpts` is a filesystem that can be mounted again, with terminals of its
    own; `pty.c` is CeeSafe now (`pty.cee`).
  - `SOCK_SEQPACKET` for Unix sockets.
  - `/proc`: a program's arguments up to 16,383 bytes, `exe` leading to the
    file itself, an open file's name in `fd`, which leads to the file through
    the mount it was opened through.
  - `test_devfilter`; `lxcgroup`'s `devices`, `lxns`'s `terminals` and
    `programs`, `lxtest`.
  - Backlog VFS-5 and LX-21 narrowed.
  - Report: `docs/audit/2026-12-24-container-devices-report.md`.
- **What container tools set and ask** (2026-12-24, `container-tools`):
  - `/proc/sys/net/ipv4/conf/INTERFACE/`: `rp_filter`, `arp_notify`, and
    `forwarding` as it is. A network's loopback is interface 1 to programs.
  - Ping sockets (`SOCK_DGRAM` of ICMP) for the groups of
    `net.ipv4.ping_group_range`.
  - Answers to the machine's own connections to a bridge's guests are let in.
  - `MS_SHARED` is taken, told to the log and has no effect: backlog LX-45.
  - `lxnet`'s parts `settings` and `ping`, `lxmsg`'s `pings`; `test_socket`.
  - Report: `docs/audit/2026-12-24-container-tools-report.md`.
- **How images are kept** (2026-12-24, `image-storage`):
  - What an overlay keeps in its layers, as Linux programs write it: device
    0:0 for a name that is gone, `trusted.overlay.opaque` for a directory
    that is replaced.
  - A memfd's seals: `vfs_add_seals`, `F_ADD_SEALS`. Backlog LX-10.
  - `chroot` in a process of several threads (invariant P39).
  - `/var/tmp`, on the disk; `NoNewPrivs` and `Seccomp` in `status`.
  - `lxtest`: `seal_tests`, `attribute_tests`.
  - Report: `docs/audit/2026-12-24-image-storage-report.md`.
- **Published ports** (2026-12-24, `published-ports`):
  - A port that the machine forwards to a guest is reached by the machine's
    own programs too (`nat_pf_dialled`), and can be for them alone.
  - `nft`, in CeeSafe: the part of Linux's that Podman's network tool uses.
  - `/etc/hosts`.
  - `test_nft`, `test_nat`, `test_socket`, `test_tap`.
  - Report: `docs/audit/2026-12-24-published-ports-report.md`.
- **A file's map as a tree** (2026-12-23, `cosmofs-file-map`, format
  version 16):
  - CFS-40: a file's map was a list of at most 4096 runs, loaded and
    stored whole for each change, so a file written in more separate
    pieces than that was refused `-EFBIG`: a sparse image, or a virtual
    machine's disk within the guest's first boot. A map that would pass
    the list's runs is made a tree now: index blocks (`CFS_KIND_EXTIDX`)
    over leaves of 253 runs, and a change reads and writes one leaf and
    the path to it. The first file that needs it raises the pool to 16;
    a pool that cannot be raised keeps the bound. Invariant CF35; CF33
    is for the pools that keep the bound.
  - The check, the scrub, the reachability walk and
    `tools/cosmofs-damage.py` follow a tree.
  - `tests/host/test_cfsmap.c` (both shapes against a model, with
    failures and thirteen kinds of damage), `cosmofs-map-tree` (1500
    runs past a list of 256), `cosmofs-map-deep` (three levels, with a
    remount, a snapshot, a dropped transaction, a cut and a broken
    root); `tools/cosmofs-file-map-probe.py`.
  - An independent review found a truncate of a tree that failed part
    way leaving the stored inode with a root the commit freed:
    `cfs_truncate` stores the inode now (`truncate_fails`).
  - Not as planned: no links between leaves, the shape told by the inode
    alone, and the conversion at the old bound (design.md, "What differs
    from the plan").
  - Backlog CFS-40 closed; CFS-39 narrowed; CFS-36 and CFS-38 stay open
    with what a lower conversion point would cost; CFS-42 opened (the
    metadata a scattered write-back takes is not charged at the write).
  - Report: `docs/audit/2026-12-23-cosmofs-file-map-report.md`.
- **ceessh 0.1.2** (2026-12-24, `ceessh-0.1.2`):
  - `ports/ceessh/`: the package goes from 0.1.1 to 0.1.2, whose server lets
    a client have more on its way, up to 16 MB, where that makes an upload
    faster.
  - `make test-ports`, step t, expects the new version and sends 24000000
    bytes to a program through it.
  - Report: `docs/audit/2026-12-24-ceessh-0.1.2-report.md`.
- **unmap-claim** (2026-12-24, `unmap-claim`):
  - `vm_user_unmap` keeps a range claimed on the space's list until its
    pages are gone. It was unlinked first, and the teardown took the pages
    of whichever thread had been given the range meanwhile. A file mapping
    that the kernel places holds `replace_lock` for as long as its claim, so
    a fork beside it meets none. Invariant M57.
  - `munmap-race` (`kernel/memory/unmaptest.cee`);
    `tools/unmap-claim-probe.py`.
  - Backlog MEM-15 opened and closed.
  - Report: `docs/audit/2026-12-24-unmap-claim-report.md`.
- **tcp-cork** (2026-12-24, `tcp-cork`):
  - `TCP_CORK`: a connection holds back less than a segment until the option
    is cleared, `TCP_NODELAY` is set, the connection is closed, or 200 ms are
    over. nginx sets it with `tcp_nopush on`, which Debian's and Ubuntu's
    configuration has, and gave no answer where it was refused.
  - `net-nonblock` and `lxtest`; `tools/tcp-cork-probe.py`.
  - Backlog NET-36 opened and closed.
  - Report: `docs/audit/2026-12-24-tcp-cork-report.md`.
- **fifo-poll** (2026-12-24, `fifo-poll`):
  - A named pipe's reader that opened with `O_NONBLOCK` polls as ready only
    once a writer has come (`fifo_ready`): its open keeps the writers'
    generation of then. It was told of the end of the file at once.
  - `ipc-fifo` and `lxtest`; `tools/fifo-poll-probe.py`.
  - Backlog VFS-17 opened and closed.
  - Report: `docs/audit/2026-12-24-fifo-poll-report.md`.
- **exit-sheds** (2026-12-24, `exit-sheds`):
  - A process's last thread gives its memory and its handles back itself
    (`process_shed`), where the reaper did, which is one for the machine and
    before every program. Invariants P34 and P40.
  - `process-user`; `tools/exit-sheds-probe.py`.
  - Backlog SMP-8 opened and closed.
  - Report: `docs/audit/2026-12-24-exit-sheds-report.md`.
- **ceessh 0.1.3** (2026-12-24, `ceessh-0.1.3`):
  - `ports/ceessh/`: the package goes from 0.1.2 to 0.1.3, whose server ends
    a program when the client has stopped reading, and whose name for
    clients begins with `OpenSSH`, which OpenSSH's client needs for that.
  - `make test-ports`, step t, expects the new version and name, and breaks
    off an endless program.
  - Report: `docs/audit/2026-12-24-ceessh-0.1.3-report.md`.
- **The firmware that stopped before the loader** (2026-12-24, `firmware-net`):
  - `scripts/qemu-run.sh` turns off the x86 firmware's IPv4 and IPv6, whose
    timers could stop it for good while it waited for the virtio-rng.
  - `tools/firmware-net-probe.py` shows both, with a slow virtio-rng.
  - Report: `docs/audit/2026-12-24-firmware-net-report.md`.
- **A transaction frees a bounded number of blocks** (2026-12-24,
  `cosmofs-free-runs`):
  - CFS-41: the list of a transaction's freed blocks grew until
    `kmalloc` refused it at 4 MiB (524,288 blocks), and every block
    after that was leaked with a line each: a file of 2 GiB deleted,
    cut or written over in one transaction.
  - CF36: a transaction that holds 65536 frees is committed after a
    write-back and between the steps of a cut; a truncate and a delete
    free in steps of 128 MiB of the map with the inode stored at each
    length, and commit a full transaction at their end; a
    mount finishes an inode it finds half deleted, in the same steps,
    once it is live.
  - `cosmofs-free-bound`; `tools/cosmofs-free-bound-probe.py`.
  - Backlog CFS-41 closed; CFS-43 opened (a snapshot's and a clone's
    delete, a rollback and the check's repair are not bounded).
  - VFS-17 opened, found in review: an unmount does not see a vnode
    between its leaving the mount's table and its release.
  - Report: `docs/audit/2026-12-24-cosmofs-free-bound-report.md`.
- **The counter that a program reads itself** (2026-12-24, `user-counter`):
  - `arch_timer_start_tick` sets `CNTKCTL_EL1.EL0VCTEN`, so ARM64 programs
    may read `CNTVCT_EL0` and `CNTFRQ_EL0`, as on Linux. Valkey does.
  - `lxtimer` has a part `counter`; `tools/user-counter-probe.py` shows the
    old answer, a SIGILL.
  - Report: `docs/audit/2026-12-24-user-counter-report.md`.
- **The machine's own programs** (2026-12-24, `aml`):
  - `drivers/acpi/aml.cee` interprets the DSDT and the SSDTs, `aml_hw.cee`
    gives them memory, ports and PCI settings, and `acpi_ns.cee` loads them
    at boot, starts their devices and runs `\_PTS` before a power-off.
  - A PC's power button ends the system as `poweroff` does.
  - `test_aml` holds the interpreter to ACPICA's answers
    (`tools/aml-cases.py`); `make test-platforms` has three boots more.
  - Report: `docs/audit/2026-12-24-aml-report.md`.
- **A stopped service has ended** (2026-12-25, `svc-stop`):
  - `svc stop` returns when the service has ended, and kills one that has not
    after 30 seconds; `svc start` waits 10 seconds instead of 200 ms.
  - `rc.test` stops a service that takes a second; `tools/svc-stop-probe.py`.
  - Backlog USR-17. Report: `docs/audit/2026-12-25-svc-stop-report.md`.
- **Devices that only the tables name** (2026-12-24, `acpi-devices`):
  - `drivers/acpi/acpi_bus.cee`: the bus `acpi`, with the devices of the DSDT
    and the SSDTs and what `_CRS` gives them. The AHCI driver takes a
    controller there by its class.
  - `acpi_events.cee`: general-purpose events, generic event devices, a
    PL061's pins; an ARM64 machine's power button ends the system in order.
  - `acpi_clock.cee`: a time and alarm device as `/dev/rtc0`.
  - `pci.ignore=` on the command line.
  - `test_acpi_devices`; `make test-platforms` has two boots more, and
    `acpi-button` on ARM64.
  - Backlog DRV-4 narrowed.
  - Report: `docs/audit/2026-12-24-acpi-devices-report.md`.
- **Directories as deep as they come** (2026-12-25, `deep-dirs`):
  - Seventy-two directories nested on the root, which any user can make, kept an
    installed system from starting again: its check of the root called itself
    for each and ran out of stack. It goes down eight now and does the rest after.
  - The same for a `ramfs` that is unmounted, and for a rename that has to find
    out whether a directory goes into itself; paths have no limit of 40 names.
  - Backlog VFS-18, CFS-44. Report: `docs/audit/2026-12-25-deep-dirs-report.md`.
- **ceessh 0.1.5** (2026-12-25, `ceessh-0.1.5`):
  - `ports/ceessh/`: the package goes from 0.1.3 to 0.1.5. Its rsync is off,
    and does not work here yet (`linux-o-path`, below, has the cause).
  - Its README no longer says that there is no seccomp: the server's process
    without rights is held to its filter.
  - Report: `docs/audit/2026-12-25-ceessh-0.1.5-report.md`.
- **A listener's port is free when it is closed** (2026-12-25, `listener-close`):
  - A network worker that wakes a socket keeps its memory and no longer the
    socket itself, so the close that a program makes is the one that frees the port.
  - `test_socket` ("socket late wake"), `tools/listener-close-probe.py`.
  - Backlog NET-38. Report: `docs/audit/2026-12-25-listener-close-report.md`.
- **A killed process says so** (2026-12-25, `kill-status`):
  - `process_doom_locked` writes the status before `kill_sig`, for each of the four
    ways in which a signal ends a process; they had it the other way round.
  - `tools/kill-status-probe.py`; `lxtrace` found it in CI.
  - Backlog SMP-9. Report: `docs/audit/2026-12-25-kill-status-report.md`.
- **What is typed ahead stays** (2026-12-25, `type-ahead`):
  - A terminal that changes between lines and single keys keeps its queued input, as
    Linux's do; it dropped it, so keys typed before a shell's prompt were lost.
  - `tty-ldisc`, `lxpty`, `tools/type-ahead-probe.py`.
  - Backlog USR-18. Report: `docs/audit/2026-12-25-type-ahead-report.md`.
- **A boot set that fits twice** (2026-12-25, `small-set`):
  - Programs, libraries and modules in the boot archive have no debug sections: 14 MiB in
    place of 27, on the disk, in the download and in the live system's memory.
  - `mkimage.sh` refuses a release's set above 30 MiB: an upgrade needs room for two.
  - Backlog PKG-13. Report: `docs/audit/2026-12-25-small-set-report.md`.
- **A listing misses nothing when files go** (2026-12-26, `tmp-listing`):
  - On `ramfs` a listing's position is the entry's own and no longer its index:
    `rm -r` of a larger directory in `/tmp` failed. A rename keeps the place.
  - CosmoFS tells a symbolic link as one.
  - `test_ramfs`, `test_cfsdir`, `lxcalls`, `tools/tmp-listing-probe.py`.
  - Backlog VFS-20, CFS-46. Report: `docs/audit/2026-12-26-tmp-listing-report.md`.
- **Directories that are only passed through** (2026-12-25, `linux-o-path`):
  - A Linux program may open a directory with `O_PATH`, as one that follows
    no symbolic link does with each on the way (musl's `O_SEARCH` is the same
    bit). It was `-EINVAL`, and ceessh's rsync failed at `/`.
  - `COSMO_O_PATH`, the kernel's own flag: no permission is asked for on the
    directory itself, and `read` and `getdents64` through it are `-EBADF`.
  - `lxpath`, in every boot test; `tools/o-path-probe.py`.
  - Backlog LX-47. Report: `docs/audit/2026-12-25-linux-o-path-report.md`.
- **ceessh 0.1.6, and its rsync** (2026-12-26, `ceessh-0.1.6`):
  - `ports/ceessh/`: the package goes from 0.1.5 to 0.1.6, made with ceesafec
    0.95.124. With `linux-o-path` above, the server's own rsync works here; the
    configuration still leaves it off.
  - Step t of `make test-ports` turns it on and copies a tree there and back
    with each `rsync` the host has; the CI image has Debian's.
  - Report: `docs/audit/2026-12-26-ceessh-0.1.6-report.md`.
- **Evicting a page costs one step** (2026-12-26, `reclaim-walk`):
  - A full page cache looked for each page it evicted on the list of all of them, with
    interrupts off, and could read an entry another thread had freed. The victim is now
    locked while it is found.
  - `test_pagecache`'s `busy_victim` and `evict_cost`, `tools/reclaim-walk-probe.py`.
  - Backlog MEM-16. Report: `docs/audit/2026-12-26-reclaim-walk-report.md`.
- **Pages are cleared before the locks** (2026-12-26, `fork-window`):
  - A fork's page tables, a new program's arguments, a thread's stack and a populated region were
    cleared with interrupts off, which under QEMU could last longer than the second that a TLB
    shootdown waits: the kernel stopped while make built a program.
  - `kernel/memory/mmutables.cee`, `vm-fork`, `vm-populate`, `tools/fork-window-probe.py`.
  - Backlog MEM-18. Report: `docs/audit/2026-12-26-fork-window-report.md`.
- **A masked processor answers a shootdown** (2026-12-26, `masked-shootdown`):
  - A processor that clears or copies a page, writes to the console or waits for a spinlock, with interrupts masked,
    answers a TLB shootdown there; it could stop the kernel, which waits a second for it.
  - A processor that waits gives the hint for it only now and then: under QEMU each one took
    the lock that a sleeping processor needs to wake.
  - `arch_mmu_shootdown_poll`, `arch_cpu_relax_long`, `shootdown-masked`, `tools/masked-shootdown-probe.py`.
  - Backlog SMP-10. Report: `docs/audit/2026-12-26-masked-shootdown-report.md`.
- **Memory moves a word at a time** (2026-12-26, `word-copies`):
  - The kernel's `memcpy`, `memmove` and `memset` go eight bytes at a time; they went one.
    A page takes an eighth of the time to clear or to copy.
  - `tests/host/test_string.c`.
  - Backlog MEM-17. Report: `docs/audit/2026-12-26-word-copies-report.md`.
- **The tests wait for the disks' nodes before they count** (2026-12-26, `vnode-count`):
  - `cosmofs-replay` and three more self-tests counted vnodes while `/dev` could still have,
    or lack, the node of a disk that had just come or gone.
  - `tools/vnode-count-probe.py`. Backlog TEST-38. Report: `docs/audit/2026-12-26-vnode-count-report.md`.
- **What a review found in the kernel** (2026-12-26, `review-kernel`):
  - Ten findings in pull requests 704 to 725, each with its test: global pages with page tables
    of their own, threads that share `/dev/tpm0`, the firmware's configuration table read too
    late, `fork`'s page tables, a held key and `/dev/input`, F1 to F5 in the shell.
  - `lockup-hard` plays an episode again whose one sample a host held up (Hyper-V).
  - `tools/review-fixes-probe.py` undoes the fixes one by one.
  - Backlog SEC-26, DRV-40, MEM-19, TEST-40. Report: `docs/audit/2026-12-26-review-kernel-report.md`.
- **What a review found in drivers, file systems and tools** (2026-12-26, `review-storage`):
  - `virtio_scsi`: a full ring, small rings, a lost REPORT LUNS, removal while a partition
    table is read, clocks that differ. Loop devices and their partitions. Raw sockets.
    Cloud metadata in chunks. Mice whose reports are described in turns. The unverified
    loader is not signed.
  - `tools/review-fixes-probe.py` undoes them one by one; `tools/cc-devnull-probe.py`; three
    probes read the test's own verdict.
  - Backlog DRV-41, BLK-14, NET-40, BOOT-18, USR-19. Report: `docs/audit/2026-12-26-review-storage-report.md`.
- **A signal may come before a process starts** (2026-12-27, `unstarted-wake`):
  - A signal to a process that was just being forked, or the end of its group, could stop the
    kernel: `sched_wake` asserted that the thread was on a processor's queue.
  - `sched-wake-unstarted`, `tools/unstarted-wake-probe.py`.
  - Backlog SMP-11. Report: `docs/audit/2026-12-27-unstarted-wake-report.md`.
- **Three tests that failed now and then** (2026-12-27, `timer-sync-wait`):
  - The self-test `timer-cancel-sync` failed when the host held the cancelling CPU for the 20 ms
    that the callback runs. The callback holds on until the cancel waits.
  - `waitqueue` gave its waiters 5 ms to wait. It looks at their state now.
  - `tools/sync-lower-bound-probe.py --delay-ms 40`, and `--no-hold`; `tools/late-waiter-probe.py`.
  - The crash test with lockdep's lock held takes that lock; it had only written its word.
  - Backlog TEST-41, TEST-42 and TEST-43. Report: `docs/audit/2026-12-27-timer-sync-wait-report.md`.
- **A timer's overruns** (2026-12-27, `timer-overrun`):
  - `timer_getoverrun` on a timer without a signal (`SIGEV_NONE`) stopped the kernel, whoever
    called it. It is 0 now, as on Linux.
  - A signal that waited while its timer was set anew kept the old setting's overruns.
  - `lxtimer`, parts `overrun` and `read`. Backlog LX-50. Report:
    `docs/audit/2026-12-27-timer-overrun-report.md`.
- **Guests and speculation** (2026-12-24, `guest-speculation`):
  - What a guest taught a processor is forgotten before another guest or any
    program runs there (`x86_spec_guest`, `aarch64_spec_guest`,
    `arch_spec_program`); buffers are cleared and, on old Intel processors, the
    first cache is emptied before each entry; the return stack or the branch
    history is refilled after each exit.
  - `test_spec` plays it through on 13 processors.
  - Backlog SEC-18 closed.
  - Report: `docs/audit/2026-12-24-guest-speculation-report.md`.
- **What random calls found** (2026-12-27, `call-fuzz`):
  - `recvmsg` with room for descriptors stopped the kernel when the receive on a unix socket was
    refused: the room was taken for their number.
  - The write-back of a file that is nearly all hole looks up its pages in the cache's table.
  - `lxfuzz` and `tools/call-fuzz-probe.py`; `lxmsg` `room`; `sparse_sync` in `test_pagecache.c`.
  - Backlog SEC-27, VFS-23 and part of TEST-9. Report: `docs/audit/2026-12-27-call-fuzz-report.md`.
- **Nobody at that address** (2026-12-25, `no-neighbour`):
  - ARP and ND tell the sender of what waited for a neighbour that never
    answered: host unreachable, as a router says it.
  - `tcp_error_notify`: an ICMP error that quotes the SYN ends a connection
    that is being opened.
  - A router's ICMP errors carry the router's address; none answers an ICMP
    error or a later fragment.
  - Backlog NET-37 closed.
  - Report: `docs/audit/2026-12-25-no-neighbour-report.md`.
- **The direct map moves too** (2026-12-25, `memory-slide`):
  - The loader puts the kernel's view of all memory a random number of GiB
    above its lowest address (`loader_map_slide`); `kaslr=off` keeps it there.
  - `test_kernel_elf`; `make test-security`'s `kaslr` stage looks at both
    addresses.
  - Backlog BOOT-14 closed.
  - Report: `docs/audit/2026-12-25-memory-slide-report.md`.
- **Sound** (2026-12-25, `sound`):
  - `/dev/dsp` (`kernel-services/audio/dsp.cee`): a WAV file as it stands, or
    the Open Sound System's requests from a Linux program.
  - The module `hda`: Intel High Definition Audio, by the codec's own map.
  - `test_sound`; `make test-sound` records what the card plays and measures
    it.
  - Backlog DRV-38 and DRV-39 opened.
  - Report: `docs/audit/2026-12-25-sound-report.md`.
- **Entropy sources that break** (2026-12-25, `entropy-health`):
  - SP 800-90B's repetition count and adaptive proportion tests on the CPU's
    random instructions, the firmware's seed and entropy devices
    (`kernel/core/entropy_health.cee`), 1024 bytes of them before any credit.
  - `test_entropy`.
  - Backlog SEC-6 closed.
  - Report: `docs/audit/2026-12-25-entropy-health-report.md`.
- **A probe that was moved** (2026-12-27, `moved-probe`):
  - `sched-load` blamed placement for a move of `test-chaos`. A batch of probes with a move in
    it is made anew.
  - Backlog TEST-44. Report: `docs/audit/2026-12-27-moved-probe-report.md`.
- **A root that comes late** (2026-12-25, `late-root`):
  - The kernel waits for the disk that `root=` names, 10 s at most: an
    installed system starts from a USB disk behind a hub, or a slow one.
  - `make test-install` starts the installed disk and the live image that way.
  - Backlog BOOT-6 closed.
  - Report: `docs/audit/2026-12-25-late-root-report.md`.
- **A dead session's last words** (2026-12-27, `guide-last-words`):
  - The guide test (`tests/guide/run_guide.py`) shows the last 30 lines of a
    session that ends or stands still before its prompt, and the tests of an
    installed system the last 150 when a line they want isn't there.
  - Backlog TEST-45, an end seen once that nobody could read, stays open.
  - Report: `docs/audit/2026-12-27-guide-last-words-report.md`.
- **No way out of a chroot** (2026-12-25, `walk-root`):
  - A program in a `chroot`, or in a container's bound directory, could climb
    out by `..` while somebody outside moved the directory that it stood on.
    The walk notices now, in the moment of the move too.
  - Supplementary groups at login work since BusyBox's `login`; a test says so.
  - Backlog SEC-3 and SEC-12 closed.
  - Report: `docs/audit/2026-12-25-walk-root-report.md`.
- **What a program asks of speculation** (2026-12-25, `spec-control`):
  - `prctl(PR_SET_SPECULATION_CTRL)`: a thread turns store bypass off for
    itself, or says that it needs no STIBP (`kernel/process/spec_control.cee`).
  - AArch64: `PSTATE.SSBS` is a program's own bit, `HWCAP_SSBS` says so, and
    neither it nor `PSTATE.DIT` is lost to a signal any more.
  - `test_spec`; `lxspec` in every boot; `tools/spec-bits-probe.py`.
  - Backlog SEC-17 closed, SEC-25 opened.
  - Report: `docs/audit/2026-12-25-spec-control-report.md`.
- **ALSA** (2026-12-25, `alsa`):
  - `/dev/snd` (`kernel-services/audio/alsa.cee`): the interface that today's
    Linux programs ask for sound, and a volume.
  - `test_alsa`; `lxalsa` in `make test-sound`.
  - Backlog DRV-39 narrowed.
  - Report: `docs/audit/2026-12-25-alsa-report.md`.
- **A chain of forks has one share** (2026-12-27, `fork-share`):
  - A new thread at the fair level begins where its creator is, not 5 ms
    before everybody (`kernel/scheduler/lead.cee`): processes that each fork
    the next kept all others from a CPU for seconds (issue 757).
  - `sched-chain`; `make test-smp1`, in CI too; `tools/fork-chain-probe.py`;
    `lxcgroup` has a limit where it waited for ever.
  - Backlog SMP-12 found and closed.
  - Report: `docs/audit/2026-12-27-fork-share-report.md`.
- **Several programs play at once** (2026-12-25, `sound-mixer`):
  - `kernel-services/audio/dsp.cee` adds the sound of up to eight programs,
    from `/dev/dsp` and ALSA alike. The second was told `EBUSY` before.
  - `test_sound` and `test_alsa` compare the sum frame by frame; two programs
    in `make test-sound`.
  - Backlog DRV-39 narrowed.
  - Report: `docs/audit/2026-12-25-sound-mixer-report.md`.
- **TCP timestamps** (2026-12-25, `tcp-timestamps`):
  - RFC 7323's option in `kernel-services/network/tcp.cee`: old segments are
    dropped, what was sent twice is timed, and a late segment is told from a
    lost one (RFC 3522). A timeout's doublings last until a round trip is
    measured, and a FIN acknowledged after a timeout counts.
  - `test_tcp`'s `tcp timestamps` and `tcp late, not lost`; two ways that
    become longer in `test_tcp_link`; `tools/tcp-again-probe.py` for the old
    faults.
  - Backlog NET-8 narrowed.
  - Report: `docs/audit/2026-12-25-tcp-timestamps-report.md`.
- **USB speakers and headsets** (2026-12-25, `usb-audio`):
  - The module `usb_audio`: the USB Audio Class 1.0 and 2.0, playing, with
    devices that have a clock of their own.
  - Isochronous transfers to a device in `xhci.c`; what a controller is told
    of an endpoint in `drivers/usb/xhci_ep.cee`; configurations of up to 2048
    bytes.
  - `dsp.cee` knows several cards: the one plugged in last plays, and the one
    before it again when that goes.
  - `test_usb_audio`; QEMU's `usb-audio` in `make test-sound`.
  - Backlog DRV-39 narrowed.
  - Report: `docs/audit/2026-12-25-usb-audio-report.md`.
- **A disk that is pulled out** (2026-12-27, `removed-errors`):
  - To the pool any error of a device that is gone is `-ENODEV`
    (`kernel-services/storage/pool.cee`), so a mirror's copy is missing and
    comes back with its disk. A driver's `-EIO` for a flush that it still held
    made it faulted.
  - `pool-copy-states`, `test_pool`, `tools/removed-disk-probe.py`;
    `make test-mirror` tells what the machine said when no copy is missing.
  - Backlog BLK-15 closed.
  - Report: `docs/audit/2026-12-27-removed-errors-report.md`.
- **Signed programs** (2026-12-25, `program-check`):
  - A setting, off by default, under which a program or library runs only when its
    SHA-512 is in a list signed by a key of the kernel's: `kernel/security/programs.cee`,
    with the page cache's count of a file's changes.
  - The system's list in the boot archive and one in each package; `/dev/programs`,
    `/var/lib/programs`.
  - The machine's choice in a firmware variable, taken back only at the machine:
    `boot/uefi/programs.cee`, `cosmo-programs`.
  - `test_programs`, `test_start_programs`; `make test-programs`.
  - Backlog BOOT-4 closed.
  - Report: `docs/audit/2026-12-25-program-check-report.md`.
- **The firmware's network on AArch64** (2026-12-27, `firmware-bootindex`):
  - `scripts/qemu-run.sh` on AArch64, and the guide's commands on both
    architectures, name the disk to start from. The firmware then leaves the
    network card alone, whose timers could stop it for good.
  - `tools/firmware-net-probe.py --arch aarch64`. Backlog TEST-48 closed.
  - Report: `docs/audit/2026-12-27-firmware-bootindex-report.md`.
- **The sound test's player** (2026-12-27, `sound-writes`):
  - `make test-sound` plays its files in writes of 64 KiB. `cat` wrote 4 KiB
    at a time, and a second write that came late left a gap of its own
    (`tools/sound-writes-probe.py`).
  - Backlog TEST-47 closed.
  - Report: `docs/audit/2026-12-27-sound-writes-report.md`.
- **A USB ring that ran dry** (2026-12-27, `usb-underrun`):
  - `xhci` took a Ring Underrun event for the end of the packet that stood where
    it points, and gave that packet back while the controller had it still.
  - `xhci_event_of_transfer`; `make test-sound`, forty beginnings more;
    `tools/usb-underrun-probe.py`.
  - Backlog DRV-42. Report: `docs/audit/2026-12-27-usb-underrun-report.md`.
- **The audit log's clock** (2026-12-27, `audit-clock`):
  - `kernel/process/audit.cee` reads the time with the log locked: two
    processors with a record each could stop the kernel.
  - `lxcgroup`'s weights with 64 threads, which `test-chaos` moves about.
  - `test_audit`; `tools/audit-clock-probe.py`.
  - Backlog SEC-28 and TEST-46 closed.
  - Report: `docs/audit/2026-12-27-audit-clock-report.md`.
- **Two tests on a busy machine** (2026-12-27, `full-table`):
  - `virtio-remove-inflight` checks what its wait saw; a bio taken before the
    hold can be completed between the two. `tools/full-table-probe.py`.
  - `lxnet` waits for a container's connections to end before it takes the way to
    it: `tools/lxnet-settled-probe.py`.
  - Backlog TEST-49 and TEST-50. Report: `docs/audit/2026-12-27-full-table-report.md`.
- **The scripts that start the system** (2026-12-25, `start-scripts`):
  - Where only signed programs run, init and `svc` ask for `/etc/rc`, the console's
    session, each service's definition and its script: `userland/lib/signedfile.cee`.
  - The ssh server's definition comes from the archive; a changed console session leaves the login.
  - `make test-programs`, two stages more.
  - Backlog SEC-1 closed. Report: `docs/audit/2026-12-25-start-scripts-report.md`.
- **A mount remembers its directories** (2026-12-26, `metadata-cache`):
  - CosmoFS keeps up to a 32nd of the memory in blocks of metadata, directories and links,
    found by a hash; it was 256 KB in a list, and directories were read from the disk each time.
  - `make test-selfhost` builds BusyBox on the installed system, with its tests: roadmap 1.2 A2.
  - Backlog CFS-45. Report: `docs/audit/2026-12-26-metadata-cache-report.md`.
- **Any screen for a program, and places from a pointer** (2026-12-28, `screen-any`):
  - `/dev/display` gives a program the screen of a display driver as well as the
    firmware's, takes rectangles, and follows a change of the display; a driver calls
    `display_attach` and its like instead of fbcon's.
  - `/dev/input` can be waited for with poll, and tells a tablet's places: `usb_hid`
    drives the pointer that virtual machines offer.
  - `make test-display`, check h; `tests/host/test_screen.c`; `screentest`.
  - Backlog DRV-16, its first part, and DRV-37 narrowed. Report:
    `docs/audit/2026-12-28-screen-any-report.md`.
- **Linux programs in the desktop** (2026-12-28, `desktop-linux`):
  - `linux-run` runs programs of a Linux distribution unpacked in a folder, and offers those with
    windows in the launcher, which has the person's own programs too. BusyBox has `chroot`.
  - The accent keys of the German and French keyboards.
  - The desktop starts with a login at the console, where Settings says so.
  - `lxwin`, a Linux program with a window, in `make test-desktop`. Report:
    `docs/audit/2026-12-28-desktop-linux-report.md`.
- **Files and Settings** (2026-12-28, `desktop-apps`):
  - `desktop/files` and `desktop/settings`, in the package `desktop`: folders, copies and a trash; the desktop's
    look, the keyboard, the pointer, and what the machine is.
  - `make test-desktop`, steps c and d; `make test-desktop-host`.
  - Backlog DRV-16 narrowed. Report: `docs/audit/2026-12-28-desktop-apps-report.md`.
- **A desktop** (2026-12-28, `desktop`):
  - `desktop/`, the package `desktop`: `cosmo-desktop`, a Wayland server in CeeSafe that draws
    a menu bar, a dock and windows with CeeUI, by the processor; a Terminal.
  - `make test-desktop` (in CosmoOS, by what the screen shows), `make test-desktop-host`.
  - Backlog DRV-16 narrowed. Report: `docs/audit/2026-12-28-desktop-report.md`.
- **A seek in `/dev/null`** (2026-12-26, `null-seek`):
  - `lseek` on `/dev/null`, `/dev/zero`, `/dev/full` and the random devices answers 0, as on
    Linux, where it refused: `chrdev_ops.rewinds`.
  - `lxdev`, part `devices`. Backlog LX-48. Report: `docs/audit/2026-12-26-null-seek-report.md`.
- **The CeeSafe compiler as a package** (2026-12-24, `ceesafec-package`):
  - `ports/ceesafec` (0.95.69, the version that builds CosmoOS), from the C it makes of
    itself; TinyCC takes gcc's atomics by value without a header.
  - `make test-ports`, step e: a program, five of CosmoOS's sources to the same C as the
    build's, and the compiler built on the system by `cc`.
  - Report: `docs/audit/2026-12-24-ceesafec-package-report.md`.
- **Packages built on the system** (2026-12-24, `pkg-build`):
  - `pkg build` and `pkg keygen`: a port's recipe with its sources' SHA-256, patches and
    scripts, built by the user `pkgbuild` without privileges and packed by `pkgpack`, in
    CeeSafe, to the same bytes as `tools/pkgbuild.py`'s. The `ports` package: hello, the
    fortunes, libdemo, zlib and sqlite.
  - `make test-ports`, step p; `tests/host/test_pkgpack.py`, `test_ports_tree.py`.
  - A process that was waited for is in no group and no user's any more (SMP-13):
    `tools/reaped-group-probe.py`.
  - Report: `docs/audit/2026-12-24-pkg-build-report.md`.
- **Signals to Hyper-V** (2026-12-28, `vmbus-signals`):
  - `vmbus` signals the host only when it had read everything before the packet
    and does not mask signals: Hyper-V let a guest that signalled for every
    packet stand still for seconds.
  - `test_vmbus`, "signals"; `tools/vmbus-signals-probe.py`.
  - `tools/hyperv-vmbus-test.sh` passed on a real Hyper-V, the network adapter's first.
  - Backlog DRV-26 and DRV-43 closed; DRV-44 and TEST-51 opened.
  - Report: `docs/audit/2026-12-28-vmbus-signals-report.md`.
- **Perl as a package** (2026-12-24, `perl-package`):
  - `ports/perl` (5.40.2, with perl-cross 1.6.2): a static perl with every extension linked
    in, its scripts and its library.
  - `make test-ports`, step l (`tests/perlport/check.pl`).
  - Report: `docs/audit/2026-12-24-perl-package-report.md`.
- **Waking on two words** (2026-12-28, `futex-wake-op`):
  - LX-51: `FUTEX_WAKE_OP` was missing, and programs made with Qt stopped before their first window.
  - `swap_user_word`: a compare and exchange of a word of the user's.
  - `lxtest`'s `wake_op_tests`, `tools/futex-wake-op-probe.py`.
  - docs/audit/2026-12-28-futex-wake-op-report.md
- **MSR values that the CPU refuses** (2026-12-28, `guest-msr-check`):
  - A guest's bad value for LSTAR, CSTAR, SFMASK, KERNEL_GS_BASE, TSC_AUX or XCR0 is its
    own #GP; under VT-x it stopped the host.
  - Self-test `hv-guest-msr` (`guest_msr.S`); `tools/guest-msr-probe.py`.
  - Backlog VIRT-16 closed; VIRT-17 and VIRT-18 opened. Report:
    `docs/audit/2026-12-28-guest-msr-report.md`.
- **Long files in memory** (2026-12-28, `memory-files`):
  - VFS-24: a Wayland terminal's 512 MiB file, of which it writes a small part, was refused at 64 MiB.
  - Shared memory may take half of the computer's; holes of a file in memory take none, and one can be punched.
  - `lxtest`'s `memory_file_tests`, `test_pagecache`'s `holes`, `tools/memory-files-probe.py`.
  - docs/audit/2026-12-28-memory-files-report.md
- **STAR too** (2026-12-28, `guest-star`):
  - A guest's STAR that an Intel CPU refuses is the guest's #GP; it stopped the host, which
    `guest-msr-check` had missed. A guest's MSR that the rules miss now fails the vCPU's
    entry and not the host (`x86_wrmsr_try`).
  - `hv-guest-msr`; `tools/guest-msr-probe.py --star`.
  - Backlog VIRT-21. Report: `docs/audit/2026-12-28-guest-star-report.md`.
- **A thread pointer that is no address** (2026-12-28, `tls-base`):
  - `SYS_thread_create`, Linux's `clone` with `CLONE_SETTLS` and a `ptrace` that sets registers
    refuse a thread pointer outside the program's addresses on x86-64, as `SYS_set_tls` and
    `arch_prctl` did: loading one that is not canonical stopped the kernel.
  - `tptest` (CeeSafe, rc.test), `lxtest`, `lxtrace`; `tools/thread-pointer-probe.py`.
  - Backlog SEC-29 closed. Report: `docs/audit/2026-12-28-thread-pointer-report.md`.
- **A mapping that moves to grow** (2026-12-28, `mremap-move`):
  - `mremap` with `MREMAP_MAYMOVE` finds another place where there is no room: `apt` with the usual
    lists of Ubuntu needs it.
  - `lxtest`; `tools/mremap-move-probe.py`. Backlog LX-9 in part. Report:
    `docs/audit/2026-12-28-mremap-move-report.md`.
- **Four tests made steady** (2026-12-29, `steady-tests`):
  - A program's line that the kernel's log cut in two is read whole; QEMU's ports are ones that the system gives to
    nobody; the longer of two sounds is measured on its own side.
  - A fifth, in the desktop's checks: a key waits until the window that it is for has the keyboard.
    And a sixth, in the kernel's own: `lockup-sample` samples again when another thread has the spinner's CPU.
  - `tests/boot/test_boot_reads.py`, `tools/steady-tests-probe.py`, `tools/window-keys-probe.py`,
    `tools/lockup-passer-probe.py`. Report:
    `docs/audit/2026-12-29-steady-tests-report.md`.
- **A pipe closed at both ends at once** (2026-12-28, `pipe-close`):
  - The release that saw both counts at zero freed the ring while the other could still be waking a
    queue in it. Each end, and each open of a FIFO, has a hold on the ring until its wakes are done.
  - `ipc-pipe` stops one release there; `tools/pipe-close-probe.py`.
  - Backlog TEST-45 closed. Report: `docs/audit/2026-12-28-pipe-close-report.md`.
- **A vCPU's whole state** (2026-12-28, `vcpu-state`):
  - `SYS_vcpu_state` (124) and `SYS_vm_state` (125): what an engine needs to suspend an x86
    guest and resume it, here or on another host of its kind; the guest's TSC goes on from
    where it was (TSC offsetting under VMX too).
  - The register check of both backends is one, in CeeSafe; `sys_vcpu_irq` too.
  - Under SVM a guest's privilege level is read from where the CPU keeps it.
  - Self-tests `hv-guest-state` (`guest_state.S`) and `hv-state-refused`.
  - Backlog VIRT-5 closed for x86; VIRT-19 and VIRT-20 opened. Report:
    `docs/audit/2026-12-28-vcpu-state-report.md`.
- **A hub freed under its removal** (2026-12-28, `usb-hub-free`):
  - `remove` told a USB hub's worker that it may free the hub and then woke it by a queue in the
    hub; a completion says it now.
  - `tools/usb-hub-free-probe.py`. Backlog DRV-47. Report: `docs/audit/2026-12-28-usb-hub-free-report.md`.
- **Exceptions that a host must see** (2026-12-28, `fault-loop`):
  - A guest's #DB and #AC exit and are given back: their delivery can go on with no end, and
    kept a host CPU for good.
  - Under VMX: DR6 says what a #DB was; ring 3's MOV to or from a debug register is #GP; a
    single step in an interrupt shadow no longer fails the entry. An INIT drops an event that
    waits, and an NMI waits for one and for the IRET of the one before it. An interrupt window that
    is no longer wanted is given up.
  - Self-tests `hv-guest-fault` (`guest_fault.S`) and `hv-guest-nmi` (`guest_nmi.S`); `tools/guest-fault-probe.py`.
  - Backlog VIRT-22 closed; VIRT-23 opened. Report: `docs/audit/2026-12-28-guest-fault-report.md`.
- **Recursions that nothing bounded** (2026-12-28, `no-unbounded-recursion`):
  - The block layer's drain of waiting bios, TCP's cutting anew after `-EMSGSIZE` and `tcp_send`
    after its buffer grew are loops: `ceesafec stack` names no recursion in either file.
  - `test_blk` (`blk_drain_depth_*`, `blk_drain_again`), `test_tcp_link` (`tcp-link-mtu-falls`);
    `tools/unbounded-recursion-probe.py`.
  - Backlog BLK-16 and NET-41 closed. Report: `docs/audit/2026-12-28-unbounded-recursion-report.md`.
- **A virtual machine on a card's network** (2026-12-28, `bridge-device`):
  - A network card can be a bridge's port (`netif_ops.promisc`; `igb` and `netvsc`). The machine keeps its address, lease
    and routes on the card, and is on the bridge by it.
  - `/dev/net/port`: a guest's place on a card's or a bridge's network, by one line, `eth0 52:54:00:12:34:56`. The kernel
    makes a card's bridge with its first guest and takes it away with the last. A guest speaks from its own hardware
    address alone.
  - A frame that `ether_output` pads leaves with its checksum finished: QEMU's 82576 counted the padding in it, and a boot
    with `QEMU_NIC=igb` failed at `net-harness`.
  - An answer of the Hyper-V host that comes too late is no longer taken for the next request's.
  - Self-test program `porttest` (`userland/tests/porttest.cee`), host tests `test_netport`, `test_netdev`, `test_igb`,
    `test_vmbus`, `test_ether`; `tools/hyperv-vmx-run.sh --mac-spoofing`.
  - Backlog NET-17: what is left of it are the other drivers; VIRT-24 and DRV-45 opened.
    Report: `docs/audit/2026-12-28-guest-on-lan-report.md`.
- **Which pages of a guest changed** (2026-12-29, `vmm-dirty-pages`):
  - `SYS_vm_mem_changes` (126): starts a log, takes the set of the pages changed since, ends it. A guest's first write to a
    page exits, is noted and runs again; the kernel's own writes count.
  - NPT and EPT have one builder, `nested.cee`, in place of `svm_npt.c` and `vmx_ept.c`.
  - Under SVM an unmap returned while a vCPU ran on with the old translation: it now makes the vCPU leave first.
  - Self-tests `hv-mem-changes` (`guest_changes.S`) and `hv-mem-unmap` (`guest_unmap.S`), `vmmtest`, host tests `test_hv` and `test_vmx`;
    `tools/guest-changes-probe.py`.
  - Backlog VIRT-4: ballooning and AArch64 are left. Report: `docs/audit/2026-12-29-guest-changes-report.md`.
- **The stack check is the build's** (2026-12-29, `stack-check`):
  - The build runs `ceesafec stack` over each CeeSafe source of the kernel and its modules, and stops at a recursion with no
    stated depth or a path past 16 KiB (`scripts/cee-gen.py --stack`, `build/rules.mk`; `CEE_STACK=0` leaves it out).
  - It found three sources that stated none. `aml_hw.cee` and `cosmofscrash.cee` had a limit; `aml.cee` had two recursions
    that a firmware table could drive without end, which now end in an error.
  - `make cee-check` (`tests/ceesafe/stack/`), `test_aml` ("aml nesting"), `tools/aml-nesting-probe.py`.
  - Backlog DRV-46 closed. Report: `docs/audit/2026-12-29-stack-check-report.md`.
- **Wi-Fi's groundwork** (2026-12-29, `wifi-groundwork`):
  - The owner asked for Wi-Fi on the MSI GE60, whose adapter is an Intel 3160. This is the part that is not Wi-Fi's own.
  - `firmware_load` reads `/lib/firmware/<name>` whole for a driver, which is a module and has no files
    (`kernel/device/firmware.cee`; self-test `firmware`).
  - A driver can say that its interface has no link: `NETIF_NOCARRIER`, `netif_set_carrier`. Such an interface is
    `NETIF_DORMANT`, not `NETIF_UP`, and its address is asked for when the link comes (`test_netif`, "a link that comes and
    goes").
  - SHA-1, HMAC, PBKDF2, AES-128 without tables, CCM and the key wrap, for WPA2 alone (`kernel/security/sha1.cee`, `aes.cee`;
    `test_wpa_crypto`, self-test `wpa-crypto`).
  - `crc32c.h` is generated from `crc32c.cee`, which pays for the C lines the above adds to `kernel/`.
  - Backlog DRV-48 (the Wi-Fi layer, the driver and the command are open), NET-42. Report:
    `docs/audit/2026-12-29-wifi-groundwork-report.md`.
- **Wi-Fi: scanning** (2026-12-29, `wifi-scan`):
  - The second unit of DRV-48: the half of Wi-Fi that is the same for every chip, as far as listing networks.
  - `wlan.cee`: a driver registers its adapter (`wlan_register`) and gets `wlanN`, an interface with no link (a chip
    that learns its address from its firmware gets the interface then, `wlan_address`); a scan is
    asked for through `/dev/net/wlan` (text both ways), the driver's `scan` runs it, its beacons come in by `wlan_rx`, and
    the networks they announce are kept, 32 for an adapter, two minutes each. A scan ends by its driver's word, by an
    errno, or after twenty seconds.
  - `wlanparse.cee`: a beacon or a probe response as a `wlan_bss`; what its RSN element means, and whether this version
    can join the network (open, or WPA2 with a passphrase and CCMP alone). Invariant N37.
  - `wifi` (`userland/system/wifi.cee`): the adapters and their networks as a table; `wifi scan`.
  - `test_wlan` (10 tests), `test_wifi` (4), `fuzz_wlan`; `test-net-login`'s stage g on a machine without an adapter,
    which is all a boot can test: QEMU has none.
  - `cksum_floor.c`'s one export moved into `mbuf_floor.c`: the CeeSafe rule's offset for `wlan_floor.c`.
  - Report: `docs/audit/2026-12-29-wifi-scan-report.md`.
- **Wi-Fi: the Intel 3160's driver, scanning** (2026-12-29, `wifi-iwm`):
  - The third unit of DRV-48: `drivers/network/iwm.cee`, module `iwm`, for `8086:08b3` and `8086:08b4`, after OpenBSD's
    `iwm(4)` and FreeBSD's.
  - Probe maps the chip and registers the adapter without an address. The first scan reads `/lib/firmware/iwm-3160-17`
    (Intel's file, which the images do not carry), runs the init program for the address and the channels and again for
    the calibration, then the regular program, and has the chip scan; frames heard go to `wlan_rx`.
  - A firmware file that expects what the driver does not do is refused with a line that says what. A firmware or
    hardware error, or the radio's switch, stops the chip; the next scan starts it again.
  - `test_iwm` (11 tests) against a simulated chip that runs a made firmware file, and with Intel's own file when
    `COSMO_IWM_FIRMWARE` names it. QEMU has no such adapter, and the laptop's has not run it yet.
  - Report: `docs/audit/2026-12-29-wifi-iwm-report.md`.
- **Wi-Fi: joining a network** (2026-12-29, `wifi-join`):
  - The fourth unit of DRV-48: the layer joins an open network or one with a passphrase (WPA2, CCMP) and carries the
    interface's frames. No driver joins yet; `iwm` answers `-ENOTSUP`.
  - `wlansta.cee` is a station for each adapter, served by one worker thread: authentication, association, the
    handshake, the data path, and what time does (requests again, a try given up, a silent access point, the next try).
    `wpa.cee` is the arithmetic: the pairwise keys, the EAPOL-Key frame, CCMP.
  - A key in use is never installed again and no packet number is used twice; the beacon's RSN element must be the
    third message's; once there are keys nothing is taken without them (invariant N38).
  - `wlan_ops` has `join`, `assoc`, `leave` and `tx` beside `scan`. `/dev/net/wlan` takes `join` and `leave` and shows
    the station's line.
  - `test_wlansta` (9 tests) with the test as access point, one of them byte for byte against a model in Python that
    shares no code with the tree; `test_wpa` (6); `fuzz_wpa`. No real access point has been joined.
  - Report: `docs/audit/2026-12-29-wifi-join-report.md`.
- **Wi-Fi: the Intel 3160's driver joins** (2026-12-29, `wifi-iwm-join`):
  - The fifth unit of DRV-48: `iwm` joins a network, sends and receives its frames, and leaves it.
  - `join`, `assoc` and `leave` are OpenBSD's `iwm_auth`, `iwm_run`, `iwm_run_stop` and `iwm_deauth`, command by
    command; `tx` is `iwm_tx` through the firmware's first data queue, with a place of memory for each frame. The
    driver reads the joined access point's beacons itself for what the firmware wants to know of its DTIM.
  - No key goes to the firmware: the layer's CCMP does the work. No rate control yet: the table of rates begins where
    the beacon's strength suggests, and the firmware goes down it with every retry.
  - A step of a join fails where `iwm(4)`'s fails: on the binding's and the station's answers, and on a command that
    goes unanswered. A firmware that does not let go of a network is stopped, and the next scan or join starts the
    chip again.
  - `test_iwm` has four tests more (fifteen), and its simulated chip knows the commands of a network and the data
    queue. QEMU has no such adapter, and the laptop's has not run it yet.
  - Report: `docs/audit/2026-12-29-wifi-iwm-join-report.md`.
- **Wi-Fi: `wifi join`** (2026-12-29, `wifi-command`):
  - The sixth unit of DRV-48: `wifi join NAME [PASSPHRASE]`, `wifi leave`, `wifi forget NAME` and `wifi up`, and
    `wifi` says what an adapter has joined.
  - A network that was joined is kept in `/etc/wifi.conf` (root's alone), the last joined first. A passphrase that is
    neither given nor kept is asked for on the terminal without echo.
  - `wifi up` joins the first kept network in range; the service `wifi` runs it at a start, and the first `wifi join`
    switches that service on. Nothing happens, and nothing is said, on a machine without an adapter.
  - `test_wifi` has three tests more (seven); `test-net-login` checks the commands on a machine without an adapter.
  - Report: `docs/audit/2026-12-29-wifi-command-report.md`.
- **Wi-Fi: the interface is set up when it is made** (2026-12-30, `wifi-up`):
  - DRV-48, after the laptop's first joins: `wlan0` was registered and left down, and nothing set it up. A network
    joined had a link and no address; an `ifconfig wlan0 up` after the join kicked a DHCP client that was not there,
    and only another join asked for an address. A join at a start (`wifi up`) left the machine without one.
  - `wlan.cee` sets the interface up when it makes it, as every Ethernet driver does after `netif_register`: dormant
    without a link, up with the first join's, and its address asked for then.
  - `test_wlan` checks it for an adapter that comes with its address and for one that learns it late;
    `tools/wlan-up-probe.py` shows the check failing without the call.
  - Report: `docs/audit/2026-12-30-wifi-up-report.md`.
- **A cable pulled out** (2026-12-30, `wired-carrier`):
  - NET-42, for the eight Ethernet drivers with a worker: `alx`, `igb`, `rtl8168`, `rtl8125`, `gve`, `ena`, `vmxnet3` and
    `usb_ether` tell the stack of their link (`netif_set_carrier`), at registration and after every pass of the worker.
  - A laptop whose cable was pulled kept its route through the wired interface, and nothing reached it by Wi-Fi.
  - `netif_set_carrier` is exported to modules, and does nothing when it is told what it knows; before, it told
    rtnetlink's watchers of a change each time.
  - `test_netif` and the drivers' tests (all but `alx`, which has none); `tools/wired-carrier-probe.py`.
  - Open in NET-42: `e1000e`, `virtio_net`, `netvsc`. Report: `docs/audit/2026-12-30-wired-carrier-report.md`.
- **ceessh 0.1.10, and a key for one folder** (2026-12-30, `ceessh-0.1.10`):
  - `ports/ceessh/`: the package goes from 0.1.6 to 0.1.10. Since 0.1.8 a line in `authorized_keys` can limit a key to
    ceessh's own rsync in one folder (`internal-rsync -d DIR`); the package's configuration is as it was.
  - Step t of `make test-ports` copies a tree there and back with such a key, and tries to get out of the folder, to run
    a command and to use sftp.
  - Backlog BUILD-15, BUILD-16. Report: `docs/audit/2026-12-30-ceessh-0.1.10-report.md`.
- **A woken thread runs at once beside an equal** (2026-12-30, `sched-wake-preempt`):
  - SMP-14: at the fair level a wake waited for the next tick, up to 4 ms, beside a thread that always wants to run. It
    interrupts that thread now when the woken one is more than 1 ms of virtual time behind (S39).
  - `kernel/scheduler/preempt.cee`; `sched-wake-fair`; `tools/wake-fair-probe.py`.
  - Report: `docs/audit/2026-12-30-wake-preempt-fair-report.md`.
- **Data alone is written back too** (2026-12-31, `cosmofs-data-writeback`):
  - CFS-47: data written over data waited in memory for a sync, a close or the bound on dirty pages. The write-back
    thread sees to it now by its age and its amount (CF38), and rests after a commit by what the commit took.
  - `cosmofs_core.cee`, `cosmofs_file.cee`; `cosmofs-writeback-data`; `tools/cosmofs-data-writeback-probe.py`.
  - Report: `docs/audit/2026-12-31-cosmofs-data-writeback-report.md`.
- **The workers' barrier waits for packets too** (2026-12-31, `net-worker-order`):
  - NET-43: `net_workers_barrier` was an item behind the worker's 64 packets a turn, so a packet that came while the
    worker was at its items was handled after the barrier had returned (N39). `net-pf-clear` failed so on one CPU.
  - `kernel-services/network/netif.cee`; `net-barrier-packets`; `tools/net-barrier-packets-probe.py`.
  - Report: `docs/audit/2026-12-31-net-barrier-packets-report.md`.
