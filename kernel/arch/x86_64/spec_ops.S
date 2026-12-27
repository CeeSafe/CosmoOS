/*
 * spec_ops.S - The parts of the speculation policy that are instructions
 * (docs/kernel/security/speculation.md; spec.cee decides).
 *
 * x86_spec_clear is the byte the three ways out to user mode test
 * (syscall_entry.S, isr.S), after the last kernel value has left
 * the registers: where it is set they run VERW on x86_spec_selector, which
 * microcode with MD_CLEAR (or FB_CLEAR, RFDS_CLEAR, AMD's VERW_CLEAR) makes
 * overwrite the processor's internal buffers. Written once by the boot CPU,
 * before any user mode and any other CPU.
 */

    .section .data, "aw", @progbits
    .globl x86_spec_clear, x86_spec_flush, x86_spec_selector, x86_pti_on
    .balign 8
    .type x86_spec_clear, @object
x86_spec_clear:
    .byte 0
    .size x86_spec_clear, 1
    .type x86_spec_flush, @object
x86_spec_flush:                 /* vmx_run.S empties the first cache before each entry */
    .byte 0
    .size x86_spec_flush, 1
    .type x86_pti_on, @object
x86_pti_on:                     /* x86/pti.h */
    .byte 0
    .size x86_pti_on, 1
    .balign 2
    .type x86_spec_selector, @object
x86_spec_selector:
    .word 0x10                  /* GDT_KERNEL_DATA: any selector VERW accepts */
    .size x86_spec_selector, 2

    .section .text, "ax", @progbits

    /* void x86_pti_set(bool on) */
    .globl x86_pti_set
    .type x86_pti_set, @function
x86_pti_set:
    movb %dil, x86_pti_on(%rip)
    ret
    .size x86_pti_set, . - x86_pti_set

    /* void x86_spec_set_clear(bool on) */
    .globl x86_spec_set_clear
    .type x86_spec_set_clear, @function
x86_spec_set_clear:
    movb %dil, x86_spec_clear(%rip)
    ret
    .size x86_spec_set_clear, . - x86_spec_set_clear

    /* void x86_spec_set_flush(bool on) */
    .globl x86_spec_set_flush
    .type x86_spec_set_flush, @function
x86_spec_set_flush:
    movb %dil, x86_spec_flush(%rip)
    ret
    .size x86_spec_set_flush, . - x86_spec_set_flush

    /* void x86_spec_clear_buffers(void): as the ways out do. */
    .globl x86_spec_clear_buffers
    .type x86_spec_clear_buffers, @function
x86_spec_clear_buffers:
    cmpb $0, x86_spec_clear(%rip)
    je 1f
    verw x86_spec_selector(%rip)
1:  ret
    .size x86_spec_clear_buffers, . - x86_spec_clear_buffers

    /* void x86_spec_refill_returns(void): 32 calls whose returns, if a
     * later `ret` were predicted from them, run into a fence. The stack
     * pointer goes back past them all at once; nothing returns there. */
    .globl x86_spec_refill_returns
    .type x86_spec_refill_returns, @function
x86_spec_refill_returns:
    .rept 32
    call 2f
1:  pause
    lfence
    jmp 1b
2:
    .endr
    addq $(32 * 8), %rsp
    lfence
    ret
    .size x86_spec_refill_returns, . - x86_spec_refill_returns

    /* uint64_t x86_spec_read_cr4(void) */
    .globl x86_spec_read_cr4
    .type x86_spec_read_cr4, @function
x86_spec_read_cr4:
    movq %cr4, %rax
    ret
    .size x86_spec_read_cr4, . - x86_spec_read_cr4

    /* void x86_spec_cpuid(uint32_t leaf, uint32_t subleaf, uint32_t words[4]):
     * eax, ebx, ecx, edx. */
    .globl x86_spec_cpuid
    .type x86_spec_cpuid, @function
x86_spec_cpuid:
    pushq %rbx
    movq %rdx, %r8
    movl %edi, %eax
    movl %esi, %ecx
    cpuid
    movl %eax, (%r8)
    movl %ebx, 4(%r8)
    movl %ecx, 8(%r8)
    movl %edx, 12(%r8)
    popq %rbx
    ret
    .size x86_spec_cpuid, . - x86_spec_cpuid

    /* uint64_t arch_index_nospec(uint64_t index, uint64_t count): `index`
     * when it is below `count`, and 0 otherwise -- by arithmetic, so the
     * answer holds on a path the processor only guessed (arch/cpu.h). */
    .globl arch_index_nospec
    .type arch_index_nospec, @function
arch_index_nospec:
    cmpq %rsi, %rdi
    sbbq %rax, %rax
    andq %rdi, %rax
    ret
    .size arch_index_nospec, . - arch_index_nospec

    .section .note.GNU-stack, "", @progbits
