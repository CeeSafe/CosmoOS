# CosmoOS — Two-CPU Validation & Scheduler/VirtIO Root-Cause Investigation

## Mission

You are working on the current CosmoOS `main` branch after PR #308.

The previous lockdep spin-contention increment has been integrated and validated.

The current authoritative remaining-work ledger is:

`docs/plan.md`

Read its current version before doing anything else.

Your next task is the first currently recommended increment:

> **Establish a trustworthy two-CPU validation baseline and address the VirtIO/scheduler failures without weakening their intended contracts.**

This is primarily an **investigation and validation milestone**, not a feature-development milestone.

Do NOT begin another lockdep feature.

Do NOT begin the quiescence memory-order milestone.

Do NOT implement unrelated items from `docs/plan.md`.

Do NOT modify scheduler policy or VirtIO synchronization merely to make tests pass.

The objective is:

> Establish causality.

For every observed failure determine whether it is:

1. a real kernel defect;
2. a test-design defect;
3. a test-placement/topology assumption;
4. a timing sensitivity;
5. an instrumentation side effect;
6. a QEMU/environment issue;
7. an already-existing baseline behavior;
8. or still unresolved.

Only fix issues after their mechanism is established.

---

# 1. Mandatory reading

Before modifying source code, read:

- `README.md`
- `docs/plan.md`
- `docs/audit/2026-09-deferred-work-inventory.md`
- `docs/audit/2026-09-lifetime-quiesce-report.md`
- the current lockdep reports
- the October 4 spin-contention report referenced by `docs/plan.md`
- scheduler documentation
- SMP documentation
- VirtIO documentation
- device lifetime/unregister documentation
- quiescence documentation
- relevant test documentation

Search the repository for the current filenames rather than assuming names.

Then inspect the actual source.

The current implementation is authoritative.

---

# 2. Establish repository state

Record:

- current branch;
- current HEAD;
- relevant merged PRs;
- compiler/toolchain versions;
- QEMU version;
- host architecture;
- target architecture;
- test configuration.

Confirm that PR #308's spin-contention work is present in the current tree.

Do not reimplement it.

Confirm the relevant implementation/report commits referenced by `docs/plan.md`.

---

# 3. Create an investigation report immediately

Create:

`docs/audit/<current-date>-two-cpu-validation-report.md`

Use this document as a live engineering notebook.

Record evidence as work proceeds.

Do not wait until the end and reconstruct conclusions from memory.

At minimum track:

- command;
- configuration;
- CPU count;
- architecture;
- test;
- result;
- duration;
- reproduction count;
- relevant logs;
- hypothesis;
- evidence for;
- evidence against;
- current conclusion.

---

# 4. Phase A — establish a clean two-CPU baseline

Before changing kernel or test code, run the relevant current `main` configuration using exactly two virtual CPUs.

The purpose is to answer:

> What does unchanged current `main` actually do with two CPUs?

Run the repository's normal supported test paths.

Determine the actual commands from the tree.

Do not invent targets.

Capture at minimum:

- boot success;
- CPU enumeration;
- AP bring-up;
- scheduler initialization;
- lockdep initialization;
- quiescence initialization;
- VirtIO initialization;
- self-test result;
- scheduler tests;
- VirtIO removal/lifetime tests;
- networking tests where relevant;
- total duration.

Repeat enough times to distinguish deterministic failures from intermittent behavior.

Do not make arbitrary changes between runs.

---

# 5. Compare CPU configurations

Where practical, compare:

    1 CPU
    2 CPUs
    3 CPUs
    4 CPUs

using otherwise equivalent configuration.

The purpose is not performance benchmarking.

The purpose is to discover topology/count-dependent behavior.

Record whether each relevant test:

- passes;
- fails;
- skips;
- hangs;
- times out;
- behaves differently.

This comparison is particularly important for the VirtIO removal test.

---

# 6. Investigation A — VirtIO removal overlap

`docs/plan.md` records a problem involving the VirtIO removal test.

The reported concern is that with only two CPUs, the placement helper may place:

- the non-preemptible read-side holder,

and

- the remover

on the same CPU.

If true, this prevents the concurrency overlap that the test is supposed to exercise.

Do NOT immediately change the placement helper.

First trace the complete test.

Identify:

- test entry point;
- worker creation;
- CPU affinity;
- placement helper;
- holder;
- remover;
- quiescence read-side section;
- unregister/remove path;
- synchronization;
- completion conditions.

Construct the intended timeline.

Conceptually:

    CPU A                        CPU B

    enter read-side
    hold reference

                                 begin removal
                                 unpublish
                                 synchronize
                                 wait

    leave read-side

                                 grace period ends
                                 release/free

Determine whether this is actually the intended contract.

---

# 7. Determine the minimum CPU requirement

Answer explicitly:

> Can this test correctly exercise its intended overlap with exactly two CPUs?

Do not guess.

Consider:

- test coordinator CPU;
- holder CPU;
- remover CPU;
- scheduler behavior;
- preemption state;
- whether coordinator can share a CPU;
- whether holder is intentionally non-preemptible;
- whether remover needs an independent runnable CPU.

Possible conclusions include:

### A. Two CPUs are sufficient

Then fix placement so the intended overlap actually occurs.

### B. Three CPUs are fundamentally required

Then encode the minimum CPU requirement explicitly and document why.

### C. The test architecture is unnecessarily restrictive

Then redesign the test while preserving the original concurrency contract.

### D. Kernel synchronization prevents the intended overlap

Then investigate the kernel defect.

Do not simply skip the test on two CPUs without proving that two CPUs cannot represent the scenario.

---

# 8. Instrument overlap rather than infer it

The test should prove that the intended overlap happened.

Add test-only evidence where appropriate.

For example, establish events equivalent to:

    HOLDER_ENTERED
    REMOVER_STARTED
    REMOVER_WAITING
    HOLDER_RELEASED
    REMOVER_COMPLETED

The test should be capable of proving:

    holder entered
        BEFORE
    remover synchronization completed

and ideally:

    remover reached synchronization wait
        WHILE
    holder remained inside the protected region

Do not rely only on timing delays.

Avoid:

    sleep(100ms)

as proof of concurrency.

Use explicit synchronization.

---

# 9. Validate the underlying lifetime contract

While investigating VirtIO removal, verify that the underlying implementation still obeys the established lifetime/quiescence architecture.

Do not redesign it.

Check:

    prevent new references
        ↓
    unpublish/unregister
        ↓
    wait for existing readers
        ↓
    synchronize
        ↓
    release references
        ↓
    free

Confirm that:

- no new lookup can acquire the object after unpublish;
- an existing reader keeps the object valid;
- removal waits for the reader where required;
- final release happens only after the required grace period;
- device callbacks/IRQ/timer/DMA lifetime rules remain valid.

If the implementation is correct and the test is wrong, fix the test—not the kernel.

---

# 10. Investigation B — scheduler observations

`docs/plan.md` records at least two two-CPU scheduler observations:

- `sched-spread`;
- `sched-balance-pair`.

One observation reported all eight workers on one CPU.

Another reported a failure in the pair-balancing test.

Do NOT assume these are scheduler defects.

Do NOT assume they are caused by lockdep.

Do NOT assume they are caused by the spin-contention increment.

Reproduce them against current `main`.

---

# 11. Understand the tests before changing anything

For each scheduler test determine:

- exact purpose;
- expected invariant;
- number of CPUs required;
- worker count;
- affinity;
- migration rules;
- scheduling policy;
- wakeup sequence;
- sampling method;
- timeout;
- success condition.

Answer:

> What property is this test actually trying to prove?

Examples might include:

- initial task spreading;
- eventual load balancing;
- worker migration;
- pair distribution;
- CPU utilization.

Do not confuse these properties.

---

# 12. Build a scheduler event timeline

Instrument sufficiently to reconstruct:

    thread creation
        ↓
    initial CPU selection
        ↓
    enqueue
        ↓
    wake
        ↓
    execution
        ↓
    balancing
        ↓
    migration
        ↓
    observed CPU

Where existing tracing/logging already provides this information, use it.

Do not add redundant infrastructure.

For each worker record where practical:

- creation CPU;
- target CPU;
- enqueue CPU;
- first-run CPU;
- later-run CPU;
- migration count;
- affinity mask;
- runqueue state relevant to the decision.

---

# 13. Inspect CPU-selection logic

Trace the actual scheduler code involved in:

- initial placement;
- wake placement;
- balancing;
- migration;
- affinity;
- CPU eligibility;
- idle CPU selection.

Identify all conditions that can legitimately keep workers on one CPU.

Do not modify policy yet.

Construct the actual decision path.

---

# 14. Compare baseline and instrumented behavior

Instrumentation can perturb scheduling.

Therefore compare:

    baseline
    light instrumentation
    detailed instrumentation

If the failure disappears under instrumentation, treat that as evidence of timing sensitivity—not proof that the problem is fixed.

Use the least invasive instrumentation capable of answering the question.

---

# 15. Compare before/after spin-contention only if possible and meaningful

If the pre-PR-#308 tree can be reproduced safely, compare relevant two-CPU behavior against it.

Do this only if it provides useful causality evidence.

Do not spend excessive time reconstructing old environments if current-main evidence is sufficient.

If comparing:

    before PR #308
    after PR #308

keep:

- CPU count;
- QEMU version;
- test configuration;
- kernel configuration

equivalent.

The purpose is to determine whether PR #308 changed scheduler behavior.

Do not assume correlation from commit timing.

---

# 16. Scheduler invariants

Review the intended scheduler invariants from documentation and implementation.

At minimum consider:

- runnable tasks are not lost;
- CPU affinity is respected;
- migration does not duplicate execution;
- per-CPU runqueue ownership remains valid;
- migration locking is correct;
- balancing does not violate scheduler locks;
- load balancing eventually makes progress where promised;
- idle CPUs can receive runnable work where policy allows.

Separate:

    correctness invariant

from:

    scheduling policy preference.

For example, imperfect spreading may be a policy-quality problem rather than a correctness defect.

Classify accordingly.

---

# 17. Lockdep interaction

Run scheduler investigation with lockdep enabled where practical.

Look for:

- lock-order warnings;
- sleep-in-atomic warnings;
- IRQ-safety warnings;
- recursive locking;
- invalid releases.

But do not conclude:

    no lockdep warning
        =
    scheduler correct

Lockdep covers synchronization invariants, not scheduler policy correctness.

---

# 18. Quiescence interaction

Because scheduler transitions are quiescent-state opportunities, ensure any scheduler instrumentation/fixes do not violate the existing quiescence architecture.

Check interactions involving:

- `schedule()`;
- idle;
- preemption;
- migration;
- CPU-local epoch state.

Do not change quiescent-point semantics as part of this milestone unless a demonstrated correctness bug requires it.

---

# 19. Timing investigations

`docs/plan.md` also records timing observations.

These are secondary to VirtIO/scheduler root-cause work.

Do not allow them to expand the milestone uncontrollably.

Record and reproduce where practical:

### AArch64 syscall fuzz

A prior run exceeded its nominal budget.

Determine whether the timeout represents:

- genuine kernel slowdown;
- QEMU variance;
- host contention;
- instrumentation;
- pathological randomized case.

Do not increase the timeout merely because one run exceeded it.

### `thrtest` / `cwdtest`

Inspect timing assumptions.

Determine whether they encode a correctness requirement or merely expected speed.

### `net-bench`

Investigate rare long runs only if reproducible.

### slirp

Do not classify slirp connection resets as a CosmoOS send-path defect without kernel evidence.

### AArch64 virtio-console

Preserve the distinction between:

- missing final virtio-console output;

and

- correct serial output.

Do not conflate console transport loss with kernel test failure.

---

# 20. Repetition strategy

For intermittent observations, use repeated runs.

Choose a reasonable count based on runtime.

Record:

    passes
    failures
    timeouts
    duration min
    duration median
    duration max

Do not report only the slowest run.

Where random seeds exist, record them.

Where they do not exist and reproducibility would materially improve investigation, consider adding deterministic seed support—but keep scope small.

---

# 21. Do not weaken contracts

This is a critical rule.

Forbidden shortcuts include:

- increasing timeout until test passes;
- reducing worker count;
- skipping two-CPU tests without justification;
- removing overlap requirements;
- weakening scheduler distribution expectations without understanding their purpose;
- adding arbitrary sleeps;
- retrying internally until success;
- suppressing lockdep output;
- ignoring a failed assertion because subsequent runs pass.

If an expectation is genuinely incorrect, change it only after documenting why.

---

# 22. Classification framework

For every investigated observation classify it as exactly one of:

### CONFIRMED KERNEL BUG

Repository evidence establishes incorrect kernel behavior.

### CONFIRMED TEST BUG

Kernel behavior is correct but test logic cannot prove the intended contract.

### TEST TOPOLOGY ASSUMPTION

Test requires a CPU/topology condition not currently encoded.

### TIMING SENSITIVITY

Behavior depends on scheduling/timing but no kernel correctness violation has yet been established.

### ENVIRONMENT/QEMU ISSUE

Evidence points outside CosmoOS.

### EXPECTED POLICY BEHAVIOR

Behavior differs from test expectation but remains within documented scheduler policy.

### STALE OBSERVATION

Cannot reproduce and current implementation evidence shows the old issue no longer applies.

### UNRESOLVED

Evidence remains insufficient.

Do not force an answer when evidence is insufficient.

---

# 23. Fix policy

Only implement a fix for:

- CONFIRMED KERNEL BUG;
- CONFIRMED TEST BUG;
- TEST TOPOLOGY ASSUMPTION where explicit handling is required.

For TIMING SENSITIVITY or UNRESOLVED:

prefer better instrumentation and reproduction over speculative code changes.

For ENVIRONMENT/QEMU ISSUE:

document the evidence and, where useful, make the harness more robust without hiding kernel failures.

---

# 24. Kernel-fix requirements

If a genuine scheduler or VirtIO kernel bug is found:

1. explain root cause;
2. identify violated invariant;
3. identify exact execution path;
4. add a regression test that fails before the fix;
5. implement the smallest correct change;
6. run the regression test;
7. run subsystem tests;
8. run lockdep;
9. run lifetime/quiescence tests;
10. run cross-architecture validation where applicable.

Do not rewrite the subsystem.

---

# 25. Test-fix requirements

If the problem is in the test:

1. document what the test intended to prove;
2. document why the old test failed to prove it;
3. preserve the original intended contract;
4. use deterministic synchronization where possible;
5. prove the new test actually reaches the intended state;
6. demonstrate that a deliberately broken implementation would cause the test to fail where practical.

A test that always passes is not useful.

---

# 26. Host/resource awareness

Development/testing may occur on resource-constrained hosts.

Do not infer kernel scalability from host saturation.

Record:

- host CPU availability;
- QEMU vCPU count;
- memory;
- concurrent jobs.

Avoid running unrelated heavy workloads while measuring timing-sensitive tests where controllable.

---

# 27. x86-64 validation

Run the relevant final validation at least for:

    x86-64 UP
    x86-64 2 CPU
    x86-64 3 CPU where needed
    x86-64 4 CPU

Use larger counts only if useful to the discovered issue.

Do not expand this milestone into the future large-CPU scaling project.

---

# 28. AArch64 validation

Run corresponding AArch64 validation to the extent supported by current CI/QEMU infrastructure.

Do not assume an x86 test fix is architecture-neutral.

Pay attention to:

- timing differences;
- scheduler behavior;
- interrupt behavior;
- virtio-console behavior.

Do not redesign AArch64 architecture in this milestone.

---

# 29. Required final tests

Use the repository's actual supported commands.

Do not invent command names.

At minimum execute the applicable equivalents of:

- clean build;
- debug build;
- release build;
- host tests;
- x86 self-tests;
- x86 two-CPU validation;
- scheduler tests;
- VirtIO tests;
- lifetime/quiescence tests;
- lockdep tests;
- AArch64 tests;
- static analysis where relevant.

If a test cannot run, document exactly why.

Never claim it passed if it did not execute.

---

# 30. Update the plan carefully

After the investigation:

update `docs/plan.md`.

Do NOT delete historical observations merely because they are resolved.

Where appropriate convert:

    unchecked observation

into:

    completed — root cause X, fixed by PR/commit Y

or:

    resolved as test assumption — evidence/report Z

or:

    remains unresolved — current evidence ...

Preserve engineering history.

Also update:

`docs/audit/2026-09-deferred-work-inventory.md`

only where the status of an actual deferred item changed.

---

# 31. Final report structure

Complete:

`docs/audit/<current-date>-two-cpu-validation-report.md`

with exactly these major sections:

1. Executive Summary
2. Repository Baseline
3. Test Environment
4. CPU-Count Matrix
5. VirtIO Removal Investigation
6. VirtIO Root Cause
7. Scheduler Test Investigation
8. `sched-spread`
9. `sched-balance-pair`
10. Scheduler Root Cause(s)
11. Lockdep Observations
12. Quiescence/Lifetime Observations
13. Timing Investigations
14. AArch64 Observations
15. Kernel Bugs Confirmed
16. Test Bugs Confirmed
17. Environment/QEMU Findings
18. Changes Implemented
19. Regression Tests
20. Validation Results
21. Remaining Uncertainty
22. `docs/plan.md` Changes
23. Recommended Next Increment
