You are working on CosmoOS (https://github.com/vkuttyp/CosmoOS), a
from-scratch hybrid-kernel OS for x86-64 and AArch64, tested under QEMU.
main is at 561b913 (PR #335 merged; CI green on both architectures).
You have no memory of earlier sessions. Everything you need about how
this project works is below or in the files named. Read before acting.

## Read first, in this order
1. prompts/ (the governing "constitution": architecture, invariants,
   coding rules, workflow). It overrides everything else.
2. README.md, docs/README.md, docs/development.md (build, run, test, CI,
   "Benchmark runs").
3. docs/plan.md (open work by section) and
   docs/audit/2026-09-deferred-work-inventory.md (§1 rows, especially
   line 77, and §7).
4. docs/testing/flakes.md (the load-sensitive list and the rule for
   joining it; how intermittent failures are recorded).
5. Recent unit reports, as examples of the expected depth and format:
   docs/audit/2026-10-08-irq-budget-report.md and
   docs/audit/2026-10-08-irqpoll-lockdep-report.md.
6. For this task: docs/kernel/device/design.md, docs/drivers/virtio/
   (design, api), docs/kernel/interrupt/design.md ("Bounded completion
   handling"), docs/kernel/quiesce/design.md, and
   docs/kernel-services/network/design.md and invariants.md (interface
   unregister, N25-N28).

## Project conventions (follow all of them)
- One unit = one branch from current main = one PR. Order of work:
  record scope and baseline -> write/update design docs and invariants
  -> smallest correct change -> validation -> update docs/plan.md, the
  inventory, docs/history/subsystem-units.md, and a dated report in
  docs/audit/YYYY-MM-DD-<topic>-report.md. Use the actual date the work
  was done.
- Prove a defect before fixing it: a deterministic test that fails on
  current main, then passes with the fix. Add a tools/<name>-probe.py
  whose --old mode restores the old behaviour in a throwaway worktree
  and shows the test failing at its own check, on both architectures.
- Never widen a time budget or weaken an assertion to make a test pass.
  A per-test budget may change only with data and the classification
  rules in flakes.md (keep / restate / widen-and-label).
- Treat any unexplained failure as a regression until shown otherwise.
  Record it in docs/testing/flakes.md with the log facts, read the
  harness verdict before the log's shape, and do not say "flaky"
  without a mechanism.
- Debug-only instrumentation and test seams go under CONFIG_DEBUG or
  CONFIG_SELFTEST. Release kernels must not change. Verify with llvm-nm
  when you touch shared paths. An unarmed test hook must cost no lock
  and no atomic read-modify-write on hot paths.
- Lockdep is on in debug builds and costs about half of every benchmark
  number. Compare like with like. Benchmarks need alternated boots
  (before, after, before, after) because the host and QEMU have per-boot
  performance modes.
- Run QEMU at default host priority. Do not start boot loops with a zsh
  `&` (it applies nice 5). Check with
  ps -o pid,pri,nice,comm -p $(pgrep -f qemu-system).
- Commit messages and docs state facts that can be checked against the
  tree: real paths, functions, numbers, run IDs.

## Validation matrix (both architectures unless stated)
make host-test; make fuzz; make analyze; debug boots at 1, 2 and 4 CPUs
(QEMU_SMP); make test-smp2; make test-chaos; make test-harness-retry;
release build and boot (ARCH=aarch64 for AArch64; BUILD=release). The
network harness must pass in every debug boot. A unit is not done until
all of these pass and CI passes on the branch on both architectures.
After merging, check the CI run on the merge commit into main. If it is
red, that is your top priority, before anything else.

## The task: open the device-lifecycle milestone (plan §13)
Milestone goal: every driver's remove, reset and failure paths are
correct under concurrency and injected faults, and devices can be bound
and unbound individually. This session does Unit 1 only, then stops.

Unit 1: virtio-net remove race (inventory §1, line 77).
Recorded by reading the code on 2026-10-08, not reproduced: vnet_remove
resets the device and pops both queues before virtq_free releases the
interrupt and disables the irq_poll. A handler or irqpoll worker pass in
that window can still run vnet_rx_done: it decrements rx_posted
unlocked, hands a frame to an unregistered interface, and re-posts
receive buffers to the reset device, which the free never returns. The
drain also frees without dma_unmap. virtio-blk was reordered against
the same shape in PR #334.

Steps:
1. Confirm against the current code (drivers/virtio/virtio_net.c,
   virtqueue.c, the irq_poll API in kernel/include/kernel/irqpoll.h, and
   netif_unregister in kernel-services/network/netif.c). State exactly
   which of the claimed effects are real.
2. Reproduce: a debug-only seam that parks a receive completion (and a
   transmit completion) across the remove, and a self-test that fails on
   main at a specific check (buffer leak count, frame delivered to an
   unregistered interface, missing dma_unmap, or rx_posted mismatch).
3. Fix with the ordering virtio-blk uses: stop interrupt and poll
   delivery (virtq_free / irq_poll_disable) before draining, unmap every
   buffer, account every posted buffer. Write the required order as an
   invariant in the virtio design doc, so other drivers can be checked
   against it.
4. Audit the same ordering in every other driver's remove and reset path
   (virtio-blk, virtio-rng, virtio-console, NVMe, AHCI, e1000e, xHCI,
   USB storage). Produce a table: driver, path, order of
   (stop interrupts / stop polls / quiesce / drain / unmap / free),
   correct or not. Fix only what is proven wrong, each with its own test
   and probe mode. Record suspicions you could not prove in the
   inventory, without fixing them.
5. Full validation matrix, report, plan, inventory and history updates,
   then a PR.

## Stop and ask me when
- a fix would change a module ABI, a syscall's behaviour, or a
  documented invariant beyond what this unit needs;
- you find a defect outside this unit's scope that is a correctness or
  security bug (record it, then ask before fixing);
- validation fails in a way you cannot attribute after one focused
  investigation;
- any of these instructions conflicts with prompts/ or the code.

## When finished, reply in this shape
1. PR number, merge state, and the CI result on the merge commit.
2. What was proven (with the failing check on main) and what was fixed.
3. The audit table.
4. Anything recorded but not fixed, with where it is recorded.
5. Validation results, one line per matrix item, both architectures.
6. Your recommendation for Unit 2 of this milestone (likely independent
   bind/unbind, or a fault-injection sweep over every remove/reset
   path), with reasons. If you think observability (plan §11: in-kernel
   symbols, crash state that survives a panic, per-CPU tracing) should
   come first instead, say so and why.

Before starting Unit 1, add a short AGENTS.md at the repo root that
summarises the "Project conventions" and "Validation matrix" sections
above, with links to the docs they come from, in its own commit. Future
sessions, with any model, then start from the same rules.