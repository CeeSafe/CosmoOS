/*
 * x86/entry.inc - What isr.S and syscall_entry.S share: the entry page and
 * the two ways between a program's page tables and the kernel's
 * (docs/kernel/security/speculation.md, "Page tables of their own").
 *
 * The page before a CPU's struct percpu is its entry page (gdt.c): the GDT,
 * the TSS, three words and a small stack. It is the one page of a CPU's that
 * both sets of tables map, apart from its IST stacks, so with a program's
 * tables in force nothing else may be read through %gs.
 *
 * A program's space has two top-level tables side by side: the kernel's view
 * of it on an even page, the program's own on the odd one after it. Going
 * from one to the other is one bit of CR3.
 */

#define PERCPU_KERNEL_STACK_TOP 8    /* asserted in kernel/percpu.h */
#define PERCPU_USER_RSP_SCRATCH 16
#define ENTRY_USER_RSP   (-4096 + 0x100)   /* asserted in gdt.c, as the others */
#define ENTRY_SCRATCH    (-4096 + 0x108)
#define ENTRY_CR3_TRAP   (-4096 + 0x110)   /* what CR3 was when user mode was last left: by a trap, */
#define ENTRY_CR3_CALL   (-4096 + 0x118)   /* by a system call (the self-test user-tables) */
#define CR3_USER         0x1000

    /* The kernel's tables, `reg` lost. */
    .macro TO_KERNEL_TABLES reg
    movq %cr3, \reg
    andq $~CR3_USER, \reg
    movq \reg, %cr3
    .endm

    /* The program's. After it: the entry page, the IST stacks and the entry
     * text, no other kernel memory. */
    .macro TO_USER_TABLES reg
    movq %cr3, \reg
    orq $CR3_USER, \reg
    movq \reg, %cr3
    .endm

    /* Overwrite the internal buffers where that does something (spec_ops.S).
     * The flags are lost. */
    .macro CLEAR_BUFFERS
    cmpb $0, x86_spec_clear(%rip)
    je .Lclear\@
    verw x86_spec_selector(%rip)
.Lclear\@:
    .endm

    /* To user mode by the IRETQ frame at %rsp on a kernel stack: every
     * register is the program's already, %gs still the kernel's, interrupts
     * off. With tables of their own the frame goes to the entry stack, whose
     * top is the per-CPU block, first. */
    .macro IRET_TO_USER pti
    CLEAR_BUFFERS
    .if \pti
    movq %rax, %gs:ENTRY_SCRATCH
    movq %rsp, %rax
    movq %gs:0, %rsp
    pushq 32(%rax)              /* ss */
    pushq 24(%rax)
    pushq 16(%rax)
    pushq 8(%rax)
    pushq (%rax)                /* rip */
    TO_USER_TABLES %rax
    movq %gs:ENTRY_SCRATCH, %rax
    .endif
    swapgs
    iretq
    .endm
