/*
 * syscall_entry.S - SYSCALL entry and SYSRET exit.
 *
 * On entry (from ring 3): rcx = user rip, r11 = user rflags, rsp = user
 * stack, IF cleared by SFMASK, GS still the user's. We swap GS, park the
 * user rsp in the per-CPU block, load the kernel stack, and build a
 * frame that mirrors an interrupt frame so diagnostics can treat both
 * alike. Arguments: rdi rsi rdx r10 r8 r9; number: rax.
 *
 * Frame layout (struct syscall_frame, top of stack first):
 *   r15 r14 r13 r12 rbp rbx   callee-saved (diagnostics)
 *   r9 r8 r10 rdx rsi rdi     arguments 6..1
 *   rax                       number in / result out
 *   rip cs rflags rsp ss      user return state
 *
 * x86_syscall_entry_pti is the same where programs have page tables of
 * their own (isr.S): until the kernel's are in force, only the entry page
 * and this section can be reached, and rsp is the one register to spare.
 */

#include <x86/entry.inc>

#define USER_CS 0x23
#define USER_SS 0x1b

    .section .entry.text, "ax", @progbits
    .macro SYSCALL_ENTRY suffix, pti
    .globl x86_syscall_entry\suffix
    .type x86_syscall_entry\suffix, @function
x86_syscall_entry\suffix:
    swapgs
    .if \pti
    movq %rsp, %gs:ENTRY_USER_RSP
    movq %cr3, %rsp
#if CONFIG_SELFTEST
    movq %rsp, %gs:ENTRY_CR3_CALL
#endif
    andq $~CR3_USER, %rsp
    movq %rsp, %cr3
    .else
    movq %rsp, %gs:PERCPU_USER_RSP_SCRATCH
    .endif
    movq %gs:PERCPU_KERNEL_STACK_TOP, %rsp

    /* iret-style return state */
    pushq $USER_SS
    .if \pti
    pushq %gs:ENTRY_USER_RSP
    .else
    pushq %gs:PERCPU_USER_RSP_SCRATCH
    .endif
    pushq %r11                  /* rflags */
    pushq $USER_CS
    pushq %rcx                  /* rip */

    pushq %rax                  /* number */
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %r10
    pushq %r8
    pushq %r9
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %r11                  /* saved for the full-restore path (SYSRET overwrites them) */
    pushq %rcx
    pushq $0                    /* flags */

    /* What user mode chose is in the frame and nowhere else: a path the
     * processor only guesses finds no register to go by. */
    xorl %eax, %eax
    xorl %ebx, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    xorl %esi, %esi
    xorl %ebp, %ebp
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    xorl %r12d, %r12d
    xorl %r13d, %r13d
    xorl %r14d, %r14d
    xorl %r15d, %r15d
    cld
    sti

    /* syscall_dispatch(nr, args[6], frame): pass a pointer to the six
     * argument slots (r9 r8 r10 rdx rsi rdi are on the stack in reverse
     * order; the C side reads them from the frame through x86_syscall_args). */
    movq %rsp, %rdi
    call x86_syscall_c

    cli

    /* x86_syscall_c stored the result in the frame's rax slot, and set
     * X86_SYSCALL_FULL_RESTORE when the frame must be returned through
     * IRETQ: a rewritten register set, or a rip SYSRET may not load. */
    testq $1, (%rsp)
    jnz 3f
    addq $24, %rsp              /* flags, rcx, r11: SYSRET reloads the latter two from rip/rflags */
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    popq %r9
    popq %r8
    popq %r10
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rax                   /* result */

    popq %rcx                   /* rip */
    addq $8, %rsp               /* cs */
    popq %r11                   /* rflags */
    CLEAR_BUFFERS
    .if \pti
    popq %gs:ENTRY_USER_RSP
    TO_USER_TABLES %rsp
    movq %gs:ENTRY_USER_RSP, %rsp
    .else
    popq %rsp                   /* user rsp; ss discarded implicitly */
    .endif
    swapgs
    sysretq

3:
    addq $8, %rsp               /* flags */
    popq %rcx
    popq %r11
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    popq %r9
    popq %r8
    popq %r10
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rax
    /* rip cs rflags rsp ss remain: an IRETQ frame, whose rip is canonical
     * (arch_user_regs_sanitize) or faults in user mode. */
    IRET_TO_USER \pti
    .size x86_syscall_entry\suffix, . - x86_syscall_entry\suffix
    .endm

    SYSCALL_ENTRY , 0
    SYSCALL_ENTRY _pti, 1

    .section .note.GNU-stack, "", @progbits
