/*
 * guest_lapic.S - A 32-bit guest that uses the local APIC in the kernel
 * (roadmap 2.0 VM4, hv-guest-lapic). Loaded at 0x1000 in a VM with the
 * irqchip; the test starts it in flat protected mode (CR0 = PE|ET).
 *
 * It loads its own GDT and IDT (an interrupt loads CS from them), then:
 *   v  the xAPIC enabled (SVR), its ID 0 and version 0x50014, and CPUID 1
 *      saying APIC, x2APIC and TSC-deadline
 *   t  with TPR 0x50, a self-IPI for 0x41 stays in IRR (class 4 <= 5)
 *   i  ... and is taken once TPR is 0 (its handler prints 'i')
 *   T  a one-shot timer (1 ms, divide by 1) through HLT (the handler)
 *   c  the current count of a 1 s timer is below its initial count
 *   x  x2APIC mode (APIC_BASE.EXTD): its ID MSR reads 0
 *   D  a TSC-deadline timer 2^21 TSC ticks out, written over a pending far one, through HLT (the handler)
 * then OUT 0x80 to its owner, which sends an MSI for 0x50:
 *   M  the handler (EOI by the x2APIC MSR)
 * then OUT 0x81 to its owner, which makes the stack's page read-only and
 * sends an MSI for 0x51. Its delivery pushes onto that page and exits; the
 * owner gives the page back and runs the guest again:
 *   R  the handler: an interrupted delivery is delivered again (VIRT-13)
 * then OUT 0x82, done. A wrong value prints 'X' and does OUT 0x81; a 0x51
 * never delivered, counting down only registers, ends in OUT 0x83.
 */
    .code32
    .globl _start
_start:
    lgdt gdtr
    /* the IDT at 0x4000: gates for 0x40, 0x41, 0x42 and 0x50 */
    movl $h40, %eax
    movl $(0x4000 + 0x40 * 8), %edi
    call gate
    movl $h41, %eax
    movl $(0x4000 + 0x41 * 8), %edi
    call gate
    movl $h42, %eax
    movl $(0x4000 + 0x42 * 8), %edi
    call gate
    movl $h50, %eax
    movl $(0x4000 + 0x50 * 8), %edi
    call gate
    movl $h51, %eax
    movl $(0x4000 + 0x51 * 8), %edi
    call gate
    lidt idtr
    cli

    /* v */
    movl $0x1FF, 0xFEE000F0             /* SVR: enabled, spurious 0xFF */
    movl 0xFEE00020, %eax               /* MOVs: the forms the kernel decodes (a CMP with memory is not) */
    testl %eax, %eax
    jne fail
    movl 0xFEE00030, %eax
    cmpl $0x00050014, %eax
    jne fail
    movl $1, %eax
    cpuid
    btl $9, %edx
    jnc fail
    btl $21, %ecx
    jnc fail
    btl $24, %ecx
    jnc fail
    movb $'v', %al
    outb %al, $0xE9

    /* t, i */
    movl $0x50, 0xFEE00080              /* TPR */
    sti
    movl $0x00040041, 0xFEE00300        /* ICR: fixed, self, vector 0x41 */
    nop
    movl 0xFEE00220, %eax               /* IRR bits 64-95 */
    btl $1, %eax
    jnc fail
    movb $'t', %al
    outb %al, $0xE9
    movl $0, 0xFEE00080                 /* TPR 0: 0x41 is taken now */
    nop
    cli

    /* T */
    movl $0x40, 0xFEE00320              /* LVT timer: one-shot, vector 0x40 */
    movl $0xB, 0xFEE003E0               /* divide by 1 */
    movl $1000000, 0xFEE00380           /* 1 ms */
    sti
    hlt
    cli

    /* c */
    movl $1000000000, 0xFEE00380        /* 1 s */
    movl 0xFEE00390, %eax
    testl %eax, %eax
    jz fail
    cmpl $1000000000, %eax
    jae fail
    movl $0, 0xFEE00380                 /* stopped */
    movb $'c', %al
    outb %al, $0xE9

    /* x */
    movl $0x1B, %ecx
    rdmsr
    orl $0x400, %eax                    /* EXTD */
    wrmsr
    movl $0x802, %ecx
    rdmsr
    testl %eax, %eax
    jnz fail
    movb $'x', %al
    outb %al, $0xE9

    /* D */
    movl $0x832, %ecx                   /* LVT timer: TSC-deadline, vector 0x42 */
    movl $0x40042, %eax
    xorl %edx, %edx
    wrmsr
    rdtsc                               /* a deadline far out first, then the near one over it: */
    addl $0x40000000, %eax              /* re-arming a pending timer (Linux does; it once panicked */
    adcl $1, %edx                       /* the host: timer_start on a pending timer) */
    movl $0x6E0, %ecx
    wrmsr
    rdtsc
    addl $0x200000, %eax
    adcl $0, %edx
    movl $0x6E0, %ecx
    wrmsr
    sti
    hlt
    cli

    /* M */
    sti
    outb %al, $0x80                     /* the owner sends an MSI for 0x50 */
    nop
    cli
    outb %al, $0x81                     /* the owner: the stack read-only, an MSI for 0x51 */

    /* R: registers only while waiting, so nothing here is a memory access */
    xorl %ebx, %ebx
    movl $200000000, %ecx
    sti
3:  testl %ebx, %ebx
    jnz 4f
    decl %ecx
    jnz 3b
    cli
    outb %al, $0x83                     /* 0x51 never came */
    jmp 1f
4:  cli
    outb %al, $0x82
1:  hlt
    jmp 1b

fail:
    movb $'X', %al
    outb %al, $0xE9
    outb %al, $0x81
2:  hlt
    jmp 2b

/* An interrupt gate at EDI for the handler at EAX. */
gate:
    movw %ax, (%edi)
    movw $0x8, 2(%edi)
    movw $0x8E00, 4(%edi)
    shrl $16, %eax
    movw %ax, 6(%edi)
    ret

h40:
    pushl %eax
    movb $'T', %al
    outb %al, $0xE9
    movl $0, 0xFEE000B0                 /* EOI */
    popl %eax
    iret
h41:
    pushl %eax
    movb $'i', %al
    outb %al, $0xE9
    movl $0, 0xFEE000B0
    popl %eax
    iret
h42:
    pushl %eax
    movb $'D', %al
    outb %al, $0xE9
    popl %eax
    jmp x2eoi
h51:
    movb $'R', %al
    outb %al, $0xE9
    movl $1, %ebx                       /* seen by the loop it returns to */
    jmp x2eoi
h50:
    pushl %eax
    movb $'M', %al
    outb %al, $0xE9
    popl %eax
x2eoi:
    pushl %eax
    pushl %ecx
    pushl %edx
    movl $0x80B, %ecx                   /* x2APIC EOI */
    xorl %eax, %eax
    xorl %edx, %edx
    wrmsr
    popl %edx
    popl %ecx
    popl %eax
    iret

    .p2align 3
gdt:
    .quad 0
    .quad 0x00CF9B000000FFFF            /* 0x08: flat 32-bit code */
    .quad 0x00CF93000000FFFF            /* 0x10: flat data */
gdtr:
    .word 23
    .long gdt
idtr:
    .word 0x51 * 8 + 7
    .long 0x4000
