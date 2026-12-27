# Speculative execution

A processor runs ahead of the program: past a branch it has not decided, into
the target it expects, with a value it has not checked. It takes back what was
wrong, but not the traces in its caches and buffers, and another program can
time those. This page says what CosmoOS assumes, what it does, and what it
leaves open. The code is `kernel/arch/<arch>/spec.cee`, which decides, and
`spec_ops.S`, which has the instructions; the boot log says the outcome on the
machine at hand.

## What is assumed

- **The attacker** runs code of their own in user mode, native or Linux, on
  any CPU, for as long as they like, and can read the clock to the cycle.
- **What is protected** is the kernel's memory, and another program's.
- **Between threads of one program** nothing is: a program that runs somebody
  else's code beside its secrets needs a process for it.
- **Microcode and firmware are up to date.** Several of the defences below are
  instructions that only updated microcode gives a meaning, or calls that only
  recent Trusted Firmware answers. The kernel loads no microcode; the
  machine's firmware does.
- **Two threads of one core** share more than can be kept apart. Where they
  are not from the same owner, turn SMT off in the firmware.
- **A guest of the hypervisor** is such an attacker too, with a kernel of its
  own: it chooses its page tables, its branches and what it reads.

## What the image does on every machine

| Against | What | Where |
|---|---|---|
| Branch target injection (Spectre v2), x86-64 | Retpolines: every indirect jump and call is a return whose guess is a loop of the kernel's own. Jump tables are off with them. | `-mretpoline`, `build/arch/x86_64.mk`; `scripts/check-retpoline.sh` reads the kernel and every module |
| The return stack left by another program, x86-64 | 32 calls whose returns lead to a fence, when a CPU goes to another program | `x86_spec_refill_returns` |
| Bounds check bypass (Spectre v1), system-call numbers and handles | `arch_index_nospec`: the index is 0 past the end by arithmetic, so also where the check was only guessed | `syscall.cee`, `handle.cee` |
| The same, addresses given to the kernel | A fence between the range check and the copy: `lfence`, `dsb nsh; isb` | `arch_user_access_begin` |
| `swapgs` skipped on a guessed path, x86-64 | `lfence` after the decision, on each of the three entries that has one | `isr.S` |
| Values user mode left in registers, x86-64 | Zeroed once they are in the frame | `syscall_entry.S`, `isr.S` |
| L1 terminal fault, x86-64 | A page-table entry without access keeps its frame's address inverted: no memory is there | `pte_make`, `mmu.c` |

An index that user code chooses and the kernel uses in another table is not
masked by these. There are few, each bounded by a check, and a new one that
leads to memory the caller should not see takes `arch_index_nospec` too.

## What it does where the processor offers it

### x86-64

`x86_spec_decide` reads CPUID and `IA32_ARCH_CAPABILITIES`. No register is
written that was not announced, since that is a fault.

- **IBRS all the time** where the processor says that is how it is meant
  (Intel's enhanced IBRS, `IA32_SPEC_CTRL`), or **automatic IBRS** (AMD from
  Zen 4, `EFER.AIBRSE`): user code cannot train what the kernel follows.
- **STIBP** where there is no enhanced IBRS: one thread of a core does not
  train the other. It costs, and is on for every program that does not say it
  needs none (below).
- **`BHI_DIS_S` and `RRSBA_DIS_S`** where enhanced IBRS leaves branch history,
  or returns that fall back on the indirect predictor.
- **IBPB** when a CPU goes from one program to another: what the first taught
  is forgotten. A program is its page tables and its pid, so `exec` counts and
  so does a process given a dead one's tables; kernel threads in between, and
  the threads of one process, do not.
- **Page tables of their own** for programs on an Intel processor without
  `RDCL_NO`, which is most of those before 2019, or on one whose maker the
  kernel does not know (below).
- **`VERW`** on every way out to user mode, and before the idle halt, where
  microcode makes it clear the buffers that MDS, TAA, MMIO stale data, RFDS
  or AMD's TSA read. A debug build does it on every processor, so that the
  emulated boots take that way out as well.

### AArch64

`aarch64_spec_decide` reads the identification registers, and asks the
firmware through SMCCC 1.1. Each CPU adds what its own core needs, and the
entry serves the neediest: a thread runs on any of them.

- **Branch history (Spectre-BHB).** An entry from user mode begins with what
  Arm gives for the core: a run of branches that fills the history (8 on
  Cortex-A72, 24 on Neoverse N1, 32 on V1, 132 on V2), `CLRBHB`, or the
  firmware's `SMCCC_ARCH_WORKAROUND_3`. Cores with FEAT_ECBHB or FEAT_CSV2_3
  need none of them, and cores that run in order never did.
- **Branch targets between programs (Spectre v2).** Cores without FEAT_CSV2
  share the predictor; `SMCCC_ARCH_WORKAROUND_1` empties it when a CPU goes to
  another program, where the firmware has it.

- **Stores kept in order (Spectre v4).** Where every core has FEAT_SSBS,
  `PSTATE.SSBS` is 0 for the kernel and for each program that starts: no load
  overtakes an older store. On an older core the firmware does the same from
  the start, if it knows `SMCCC_ARCH_WORKAROUND_2`, and is not told to stop.

### What a program may ask

A program with secrets and somebody else's code in one process (a browser, a
JIT) asks for more, and one without them for less, thread by thread:
`prctl(PR_SET_SPECULATION_CTRL)`, as on Linux (`spec_control.cee`). The rules
are the same on both architectures; what can be changed is the machine's
answer (`arch_spec_has`).

| | At the start | May be asked | How it is done |
|---|---|---|---|
| Store bypass, x86-64 | a load may overtake a store | off; off for good; off until `exec` | `SSBD` in `IA32_SPEC_CTRL`, or in `VIRT_SPEC_CTRL`, which hypervisors give guests on AMD's first Zen: written when a CPU goes to a thread that wants it otherwise than the last |
| Store bypass, AArch64 with FEAT_SSBS | off | on; off for good; off until `exec` | `PSTATE.SSBS`, among the program's own registers |
| Branch targets from the core's other thread, x86-64 with STIBP | kept apart | not needed; kept for good | `STIBP`, as above |
| The first cache emptied when a thread leaves a CPU | no | nothing (`EPERM`) | |

A thread's wish goes on to the threads and children it makes; `exec` keeps it.
Where nothing can be changed the answers say how it is: always on, always off
or not affected. `/proc/PID/status` has the two lines Linux has.

x86-64 starts with the bypass on because every load of every program would pay
for having it off, which is Linux's choice too. AArch64 starts with it off
because that is what this kernel always did there, and a weaker start is not
for a program's author to find out about. A program may also turn the bit
itself where FEAT_SSBS2 is (`HWCAP_SSBS`), as Arm means it to be used.

**`PSTATE.DIT`** is a program's own bit too, on cores that have it: with it set,
the time that arithmetic takes tells nothing of the numbers. It and
`PSTATE.SSBS` outlast a signal, a tracer's stop, `fork` and a new thread. A
thread that asked for its loads to stay behind its stores never gets `SSBS`
back from registers that were put away before: it may have asked in a signal's
handler, whose return would undo that (Linux lets it).

### Guests

A virtual processor runs in a program's thread, between two of the kernel's
instructions, and the same three questions come up on each side of it.

| Against | What | Where |
|---|---|---|
| Another guest's branches, or a program's, steering this one | IBPB (AArch64: the firmware's call) before the entry, when this guest processor was not the last to run on the CPU | `x86_spec_guest`, `aarch64_spec_guest` |
| The guest's branches steering the program that runs it, or the next one | The same, when that program goes back to its own code (`vcpu_run` returns), or another gets the CPU | `arch_spec_program`, `x86_spec_run` |
| The guest's branches steering the kernel | IBRS and retpolines, as for user code; x86-64 refills the return stack before the first return after an exit; AArch64 clears branch history before the first indirect branch | `svm_run.S`, `vmx_run.S`; `aarch64_spec_guest_left` |
| The internal buffers | `VERW` as the last thing before the entry: on AMD always, on Intel where a way out to user mode does it | `svm_run.S`, `vmx_run.S` |
| L1 terminal fault: a guest's own page table names any address, and the processor looks for it in the first cache | The first cache is emptied before each entry, on an Intel processor without `RDCL_NO` that does not say it need not be, after the kernel's own registers went to its stack | `vmx_run.S`, `IA32_FLUSH_CMD` |

An exit that the kernel answers itself and then goes back in costs no IBPB:
nobody else has run. Emptying the first cache at every entry is dearer than
Linux's choice, which does it only after the kernel has done something it
thinks worth hiding; those processors are old, and the simple rule is the one
that cannot be wrong.

A guest is not told of `IA32_SPEC_CTRL` or `IA32_PRED_CMD`: CPUID does not
announce them, so between its own programs it has retpolines and no more.

## Page tables of their own

The kernel is mapped, without access, while user code runs. An Intel processor
without `RDCL_NO` lets a load go ahead of that check, and a program can time
what it found (Meltdown). There, and only there, a program runs with other
tables than the kernel (`pti.cee`, `x86/entry.inc`).

**Two top-level tables for each space**, side by side: the kernel's view on an
even page, the program's own on the odd one after it, so that one bit of CR3
is the difference. `arch_mmu_map` writes an entry for the program's half of the
address space into both; everything below them is shared, so nothing else in
the memory manager knows of it.

**What of the kernel a program's own table has** is what a processor touches
before the kernel's tables are in force, or after they no longer are:

| Mapped | Pages | What it holds |
|---|---|---|
| The entries' text: `.entry.text`, from `isr.S` and `syscall_entry.S` | 4 or 5 | code that is public |
| The IDT | 1, read only | addresses of that code |
| Each CPU's entry page, the one before its `struct percpu` | 1 | GDT, TSS, three words and a stack for one frame |
| Each CPU's four stacks for NMI, `#MC`, `#DF` and `#DB` | 8 | the registers of what was interrupted, and that handler's own frames |

**A trap** from user mode arrives on the entry page's stack, changes to the
kernel's tables, and moves its frame to the thread's kernel stack. **A system
call** has no frame and no stack: it parks the program's stack pointer in the
entry page and changes tables with the one register it has. **The way out**
goes through the same page backwards, after `VERW`. The four vectors that can
arrive anywhere, between two of those instructions too, keep the CR3 they found
in a register and put it back.

**What it costs.** Two more writes of CR3 for each entry from user mode. The
kernel's translations may not stay in the TLB while the program runs, so global
pages are off (each CPU clears CR4.PGE, which the firmware may have left set), and
so are tags (PCID): with both off each write empties the TLB.
Tags for the two halves would save most of that, and are SEC-20.

**What a program still learns:** where those pages are, and with that where the
image is ([the slide](../arch/design.md)).

## What stays open

The second line of the boot log names these for the processor it runs on, as a
warning where one of the first three is among them.

- **The first cache to guests** on an Intel processor without `RDCL_NO` whose
  microcode has no `IA32_FLUSH_CMD`: update the firmware.
- **The other thread of a guest's core** shares that cache and those buffers
  while the guest runs. Turn SMT off where guests are not trusted.

- **Meltdown** on Arm's Cortex-A75: the kernel is mapped, without access, while
  user code runs, and that core lets it be read all the same, SEC-16. Such a
  machine should run no code its owner does not trust.
- **Internal buffers** on an Intel processor whose microcode has no
  `MD_CLEAR`: update the firmware.
- **Returns** (Retbleed, SRSO) on AMD before Zen 5 and Intel's Skylake
  generation, whose own remedy, IBRS set at each entry, is not done: SEC-16.
- **Branch history** on a processor that has neither a control nor an entry
  sequence this kernel knows.
- **Branches between programs** where there is no IBPB and no firmware call.
- **Store bypass** (Spectre v4): a load may read what an older store is about
  to replace, within one program. On x86-64 it is on for a program that does
  not ask; a processor or firmware with no switch leaves it on for all. AMD's
  first Zen and the two families before it have one on bare metal, in a
  register for the whole core, that this kernel does not use, SEC-25.
- **Not looked at:** gather data sampling and indirect target selection on
  Intel, which are microcode's to fix, and Inception's phantom calls.

## Tests

- `test_spec` (host): 14 x86 processors and 14 Arm cores, each written from
  its maker's documents, get exactly the registers, bits and entry they should,
  and the boot log names what is open; a simulated x86 processor faults on
  anything it did not announce, over 200,000 random combinations; a machine
  with two kinds of core; firmware too old to be asked.
  A guest processor among programs and other guests is played through on each:
  who is forgotten when, and that nothing is when nobody else ran.
  What a thread may ask is played through on every one of the x86 processors,
  register by register; the rules are written out a second time and compared
  for every wish on every kind of machine.
- `lxspec` (every boot): the calls, and `/proc/self/status`. QEMU's x86-64 and
  its Cortex-A72 have no switch, so there it sees the refusals; the guard boot
  on AArch64 has a Cortex-A76, where it changes its own bit, finds it in the
  frame of a signal, in its threads and children and after `exec`, and one of
  `make test-platforms`' machines has a Neoverse V1, which has `PSTATE.DIT` too.
  `tools/spec-bits-probe.py` shows it the old kernels, `--old dit` and
  `--old return`.
- Every x86-64 debug boot runs its guests through `VERW` and the refill, and
  every AArch64 boot on QEMU's Cortex-A72 through the history's branches.
- `uaccess` and `uaccess-guard` (boot): the masked index over all 64 bits, and
  a page without access keeps its frame.
- Every boot test requires both log lines. QEMU's Cortex-A72 needs the entry
  sequence, so every AArch64 boot runs it; the debug x86-64 boots run `VERW`,
  the refill and the retpolines.
- `make test-guard` on x86-64 has a processor of a maker the kernel does not
  know, which gets the cautious reading, so all of that boot's programs have page tables of
  their own. The self-test `user-tables` requires that a program's table has the
  entries' pages and no other of the kernel's, page by page over the whole half,
  that the stack, the per-CPU block, the kernel's data and text and the direct
  map are absent from it, and that programs were running with it when they were
  interrupted and when they called.
- `make analyze` runs `check-retpoline.sh`.

What none of this shows is that a secret cannot be read: that takes the real
processors and the published attacks. Nothing here has run on one yet.
