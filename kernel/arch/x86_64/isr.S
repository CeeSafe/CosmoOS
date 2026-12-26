/*
 * isr.S - Interrupt and exception entry stubs.
 *
 * 256 stubs of exactly 16 bytes each, so idt.c can compute stub i as
 * x86_isr_stubs + i * 16 without a table in the binary. Vectors that push
 * a hardware error code (8, 10-14, 17, 21, 29, 30) skip the dummy push so
 * the frame layout is uniform (see x86/trapframe.h).
 *
 * The common path saves the general registers, decides SWAPGS from the
 * saved CS (ring 3 arrived with the user's GS base), calls C with the
 * frame pointer, restores, and returns with IRETQ.
 *
 * Four vectors cannot use that rule: #DB (1), NMI (2), #DF (8) and #MC
 * (18) can arrive at any instruction, including the SYSCALL entry
 * window between `swapgs` and the kernel-stack load (CS is already the
 * kernel's but GS is still the user's and RSP the user's) and the
 * SYSRET exit window after `popq %rsp` (RSP is the user's again). They
 * take the paranoid path: the IDT gives each its own IST stack, and
 * isr_paranoid decides SWAPGS from the GS base MSR itself (a kernel
 * per-CPU block is a higher-half address; a user GS base never is),
 * remembering the decision for the exit. Nothing on that path may
 * schedule or deliver signals (x86_trap_paranoid). Documented in
 * docs/kernel/arch/design.md and invariants I-ARCH-7, I-ARCH-15.
 *
 * A #DB from ring 3 (a tracer's single step) is in no such window, and its
 * signal must reach the program before the next instruction does: isr_debug
 * moves its frame to the thread's kernel stack and takes the common path.
 *
 * There are two sets of stubs. The IDT leads to x86_isr_stubs, or, on a
 * processor where user code can read what the kernel only forbids it
 * (Meltdown), to x86_isr_stubs_pti: programs then run with page tables of
 * their own, in which this section is all there is of the kernel's text. An
 * interrupt from ring 3 arrives on the entry stack (x86/entry.inc), goes to
 * the kernel's tables and moves to the thread's stack, as a #DB always did;
 * the way out goes back over the entry stack. The paranoid vectors look at
 * CR3 as they look at the GS base, for either may be in force at them.
 */

#include <x86/entry.inc>

#define MSR_GS_BASE 0xC0000101

    .section .entry.text, "ax", @progbits

    .macro PUSH_REGISTERS
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    .endm

    .macro POP_REGISTERS
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    .endm

    /* The 256 stubs, and the paths they lead to, each name with `suffix`. */
    .macro ISR_ENTRIES suffix, pti

    .globl x86_isr_stubs\suffix
    .type x86_isr_stubs\suffix, @object
    .balign 16
x86_isr_stubs\suffix:
    .set vec, 0
    .rept 256
    .balign 16
    .if vec == 8 || vec == 10 || vec == 11 || vec == 12 || vec == 13 || vec == 14 || vec == 17 || vec == 21 || vec == 29 || vec == 30
    /* CPU pushed an error code */
    .else
    pushq $0
    .endif
    pushq $vec
    .if vec == 1
    jmp isr_debug\suffix
    .elseif vec == 2 || vec == 8 || vec == 18
    jmp isr_paranoid\suffix
    .elseif \pti
    jmp isr_first\suffix
    .else
    jmp isr_common\suffix
    .endif
    .set vec, vec + 1
    .endr
    .size x86_isr_stubs\suffix, . - x86_isr_stubs\suffix

    /* The stub's vector and error code, then rip, cs, rflags, rsp and ss,
     * on the debug IST stack, or, for every other vector when programs have
     * their own tables, on the entry stack. From ring 3 the thread's kernel
     * stack is empty, and the frame moves there. */
    .type isr_debug\suffix, @function
isr_debug\suffix:
    testb $3, 24(%rsp)
    jz isr_paranoid\suffix
    .if \pti
    jmp isr_move\suffix
isr_first\suffix:
    testb $3, 24(%rsp)
    jz isr_common\suffix
isr_move\suffix:
    .endif
    swapgs
    lfence                      /* not with the user's GS on a guessed path */
    pushq %rax
    .if \pti
    movq %cr3, %rax
#if CONFIG_SELFTEST
    movq %rax, %gs:ENTRY_CR3_TRAP
#endif
    andq $~CR3_USER, %rax
    movq %rax, %cr3
    .endif
    movq %rsp, %rax
    movq %gs:PERCPU_KERNEL_STACK_TOP, %rsp
    pushq 56(%rax)              /* ss */
    pushq 48(%rax)
    pushq 40(%rax)
    pushq 32(%rax)
    pushq 24(%rax)              /* rip */
    pushq 16(%rax)
    pushq 8(%rax)               /* vector */
    movq (%rax), %rax
    swapgs                      /* isr_common does its own */
    jmp isr_common\suffix
    .size isr_debug\suffix, . - isr_debug\suffix

    /*
     * Paranoid entry: on an IST stack (the IDT put us here), interrupts
     * off (interrupt gate). Save the frame, then read the GS base MSR: if
     * it is not a kernel address the interrupted context had the user's
     * GS (ring 3, or ring 0 inside a SYSCALL/SYSRET window), so swap and
     * remember it in rbx, which the C call preserves and the frame pop
     * restores afterwards. CR3 likewise, in r12.
     */
    .type isr_paranoid\suffix, @function
isr_paranoid\suffix:
    PUSH_REGISTERS

    .if \pti
    movq %cr3, %r12
    testq $CR3_USER, %r12
    jz 4f
    TO_KERNEL_TABLES %rax
4:
    .endif
    movl $MSR_GS_BASE, %ecx
    rdmsr                       /* edx:eax = GS base */
    xorl %ebx, %ebx
    testl %edx, %edx            /* bit 63 set: a kernel address, GS already ours */
    js 1f
    swapgs
    movl $1, %ebx
1:
    lfence                      /* the kernel's GS is in before anything goes through it */
    cld
    mov %rsp, %rdi
    call x86_trap_paranoid

    testb $3, 144(%rsp)
    jz 3f
    CLEAR_BUFFERS
3:
    testl %ebx, %ebx
    jz 2f
    swapgs
2:
    .if \pti
    testq $CR3_USER, %r12
    jz 5f
    movq %r12, %cr3             /* the IST stack is in both */
5:
    .endif
    POP_REGISTERS
    add $16, %rsp
    iretq
    .size isr_paranoid\suffix, . - isr_paranoid\suffix

    .type isr_common\suffix, @function
isr_common\suffix:
    PUSH_REGISTERS

    /* From ring 3 the GS base is the user's: swap to the kernel's. The
     * saved CS sits above the 15 registers, vector, and error code:
     * offset 15*8 + 16 + 8 = 144. */
    testb $3, 144(%rsp)
    jz 1f
    swapgs
1:
    /* The kernel's GS is in, whichever way that went, before anything goes
     * through it; and no register still holds what user mode chose (rbp
     * stays: a backtrace through a kernel frame follows it). */
    lfence
    xorl %eax, %eax
    xorl %ebx, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    xorl %esi, %esi
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    xorl %r12d, %r12d
    xorl %r13d, %r13d
    xorl %r14d, %r14d
    xorl %r15d, %r15d
    cld
    mov %rsp, %rdi
    call x86_trap_dispatch

    /* Interrupts are off here (the dispatch tail leaves IF clear), so
     * nothing can run on the way out. */
    testb $3, 144(%rsp)
    jz 2f
isr_leave\suffix:
    POP_REGISTERS
    add $16, %rsp               /* vector and error code */
    IRET_TO_USER \pti
2:
    POP_REGISTERS
    add $16, %rsp
    iretq
    .size isr_common\suffix, . - isr_common\suffix
    .endm

    ISR_ENTRIES , 0
    ISR_ENTRIES _pti, 1

    /* void x86_user_return(const struct arch_trap_frame *frame) __noreturn:
     * to user mode with every register from `frame`, which is on the
     * thread's kernel stack. Interrupts are off. */
    .globl x86_user_return
    .type x86_user_return, @function
x86_user_return:
    movq %rdi, %rsp
    cmpb $0, x86_pti_on(%rip)   /* spec_ops.S */
    je isr_leave
    jmp isr_leave_pti
    .size x86_user_return, . - x86_user_return

    .section .note.GNU-stack, "", @progbits
