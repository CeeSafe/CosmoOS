/*
 * hvcall.S - Hyper-V's hypercall page and the call through it, and CPUID and the MSRs, for drivers/vmbus/vmbus.cee
 * (DRV-20).
 *
 * A guest of Hyper-V makes a hypercall by calling the page whose guest-physical address it wrote to
 * HV_X64_MSR_HYPERCALL: the hypervisor lays its own code over that page (vmcall or vmmcall, whichever the processor
 * has). The page is one of the kernel's text pages, so it is already mapped executable; until the MSR names it, it
 * holds int3, and a call there traps.
 *
 * uint64_t hv_hypercall(uint64_t control, uint64_t input, uint64_t output)
 *     control: the call code and its flags (TLFS "Hypercall Inputs"); input and output: the guest-physical addresses
 *     of the parameter pages, or for a fast call (bit 16) the parameters themselves. Returns RAX, the result value
 *     (its low 16 bits the status, 0 on success). The hypervisor changes only RAX (and for a fast call with output,
 *     RDX and R8, which are caller-saved).
 * uint64_t hv_hypercall_page(void)
 *     the page's kernel virtual address.
 * void hv_cpuid(uint32_t leaf, uint32_t regs[4])
 *     CPUID with subleaf 0: EAX, EBX, ECX and EDX into regs.
 * uint64_t hv_rdmsr(uint32_t msr), void hv_wrmsr(uint32_t msr, uint64_t value)
 *     the synthetic MSRs (vmbus.cee is CeeSafe, which has no inline assembly).
 */

    .text
    .balign 4096
hv_page:
    .fill 4096, 1, 0xcc

    .globl hv_hypercall
    .type hv_hypercall, @function
hv_hypercall:
    mov %rdx, %r8          /* output */
    mov %rsi, %rdx         /* input */
    mov %rdi, %rcx         /* control */
    call hv_page
    ret
    .size hv_hypercall, . - hv_hypercall

    .globl hv_hypercall_page
    .type hv_hypercall_page, @function
hv_hypercall_page:
    lea hv_page(%rip), %rax
    ret
    .size hv_hypercall_page, . - hv_hypercall_page

    .globl hv_cpuid
    .type hv_cpuid, @function
hv_cpuid:
    mov %rsi, %rdx
    xor %esi, %esi
    jmp x86_spec_cpuid     /* spec_ops.S */
    .size hv_cpuid, . - hv_cpuid

    .globl hv_rdmsr
    .type hv_rdmsr, @function
hv_rdmsr:
    mov %edi, %ecx
    rdmsr
    shl $32, %rdx
    or %rdx, %rax
    ret
    .size hv_rdmsr, . - hv_rdmsr

    .globl hv_wrmsr
    .type hv_wrmsr, @function
hv_wrmsr:
    mov %edi, %ecx
    mov %rsi, %rax
    mov %rsi, %rdx
    shr $32, %rdx
    wrmsr
    ret
    .size hv_wrmsr, . - hv_wrmsr

/*
 * bool x86_wrmsr_try(uint32_t msr, uint64_t value)
 *     WRMSR; false, and nothing written, when the CPU refuses the value.
 * bool x86_wrmsr_refused(uint64_t *rip)
 *     Whether a #GP at *rip is that WRMSR's, and then *rip is where it goes
 *     on (x86_trap_dispatch). Not the exception table's: that is for user
 *     copies, a #GP in which is a kernel bug.
 */
    .globl x86_wrmsr_try
    .type x86_wrmsr_try, @function
x86_wrmsr_try:
    mov %edi, %ecx
    mov %rsi, %rax
    mov %rsi, %rdx
    shr $32, %rdx
1:  wrmsr
    mov $1, %eax
    ret
2:  xor %eax, %eax
    ret
    .size x86_wrmsr_try, . - x86_wrmsr_try

    .globl x86_wrmsr_refused
    .type x86_wrmsr_refused, @function
x86_wrmsr_refused:
    lea 1b(%rip), %rdx
    xor %eax, %eax
    cmp %rdx, (%rdi)
    jne 3f
    lea 2b(%rip), %rdx
    mov %rdx, (%rdi)
    mov $1, %eax
3:  ret
    .size x86_wrmsr_refused, . - x86_wrmsr_refused

    .section .note.GNU-stack, "", @progbits
