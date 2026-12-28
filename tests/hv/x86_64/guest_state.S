/*
 * guest_state.S - Real-mode guest: a whole vCPU's state, saved and restored
 * (VIRT-5, hv-guest-state; docs/kernel-services/virtualization/testing.md).
 * Loaded at 0x1000, in a VM with the irqchip whose TSC its owner has set to
 * 2^60. It gives every kind of state a value, leaves an interrupt requested
 * and a timer running, and reads port 0x81. There its owner saves it, makes
 * the VM again, restores it and answers 0x5A. Then one character to port
 * 0xE9 per check, its letter when the state is there and '-' when not:
 *
 *   'I'  the IN's answer
 *   'G'  the general registers, and CR2
 *   'F'  x87's stack, MXCSR and an XMM register
 *   'X'  XCR0
 *   'M'  STAR, LSTAR, KERNEL_GS_BASE, SYSENTER_EIP, PAT
 *   'Q'  MTRRdefType and a variable range
 *   'H'  Hyper-V's guest OS id and a SINT
 *   'D'  DR0 (on Intel; the SVM backend does not keep it)
 *   'T'  the TSC went on from where it was
 *   'V'  the requested interrupt, once interrupts are on
 *   'A'  the APIC's TSC-deadline timer, when it is due
 *   out 0x80
 */
    .code16
    .globl _start

.macro set msr, hi, lo
    movl $\msr, %ecx
    movl $\hi, %edx
    movl $\lo, %eax
    wrmsr
.endm

/* %bp becomes 1 when the MSR is something else. */
.macro is msr, hi, lo
    movl $\msr, %ecx
    rdmsr
    cmpl $\hi, %edx
    jne 1f
    cmpl $\lo, %eax
    je 2f
1:  movw $1, %bp
2:
.endm

.macro say ch
    movb $\ch, %al
    call report
.endm

_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7000, %sp
    movw $requested, 0x41 * 4
    movw %ax, 0x41 * 4 + 2
    movw $deadline, 0x40 * 4
    movw %ax, 0x40 * 4 + 2

    /* x87, SSE and XCR0. */
    movl $1, %eax
    cpuid
    movl %ecx, features
    movl %cr4, %eax
    orl $(1 << 9), %eax                 /* OSFXSR */
    testl $(1 << 26), features          /* XSAVE */
    jz 1f
    orl $(1 << 18), %eax                /* OSXSAVE */
1:  movl %eax, %cr4
    movl %cr0, %eax
    andl $~(1 << 2 | 1 << 3), %eax      /* EM, TS */
    movl %eax, %cr0
    movl $3, xcr0
    testl $(1 << 26), features
    jz 2f
    testl $(1 << 28), features          /* AVX */
    jz 1f
    movl $7, xcr0
1:  xorl %ecx, %ecx
    xorl %edx, %edx
    movl xcr0, %eax
    xsetbv
2:  fninit
    fldl2t                              /* 3.32: 3 when it is stored */
    ldmxcsr mxcsr
    movups pattern, %xmm5

    set 0xC0000081, 0x00230010, 0
    set 0xC0000082, 0xFFFFFFFF, 0x80001000
    set 0xC0000102, 0xFFFFFFFF, 0x80003000
    set 0x176, 0, 0x6800
    set 0x277, 0x00070105, 0x00070106
    set 0x2FF, 0, 0xC06
    set 0x202, 0, 0x80000000
    set 0x203, 0xF, 0x80000800
    set 0x40000000, 0x00010203, 0x04050607
    set 0x40000092, 0, 0x100E3
    movl $0x12345678, %eax
    movl %eax, %dr0

    /* The APIC, as x2APIC: a request held by IF, and a deadline. */
    set 0x1B, 0, 0xFEE00D00
    set 0x80F, 0, 0x1FF
    set 0x83F, 0, 0x41                  /* to itself */
    set 0x832, 0, 0x40040
    rdtsc
    movl %eax, before
    movl %edx, before + 4
    addl $0x40000000, %eax              /* some tenths of a second */
    adcl $0, %edx
    movl %eax, due
    movl %edx, due + 4
    movl $0x6E0, %ecx
    wrmsr

    movl $0x5A5A1000, %eax
    movl %eax, %cr2
    movl $0xB0B1B2B3, %ebx
    movl $0xC0C1C2C3, %ecx
    movl $0xD0D1D2D3, %edx
    movl $0xE0E1E2E3, %esi
    movl $0xF0F1F2F3, %edi
    movl $0xA0A1A2A3, %ebp
    movl $0x11111111, %eax
    inb $0x81, %al                      /* saved and restored here */

    cmpl $0x1111115A, %eax
    movl %ebp, held
    movw $0, %bp                        /* flags stay */
    je 1f
    incw %bp
1:  say 'I'
    cmpl $0xB0B1B2B3, %ebx
    jne 1f
    cmpl $0xC0C1C2C3, %ecx
    jne 1f
    cmpl $0xD0D1D2D3, %edx
    jne 1f
    cmpl $0xE0E1E2E3, %esi
    jne 1f
    cmpl $0xF0F1F2F3, %edi
    jne 1f
    cmpl $0xA0A1A2A3, held
    jne 1f
    movl %cr2, %eax
    cmpl $0x5A5A1000, %eax
    je 2f
1:  incw %bp
2:  say 'G'

    fistps number
    cmpw $3, number
    jne 1f
    stmxcsr number
    movl number, %eax
    cmpl mxcsr, %eax
    jne 1f
    movups %xmm5, held
    movw $held, %si
    movw $pattern, %di
    movw $16, %cx
    cld
    repe cmpsb
    je 2f
1:  incw %bp
2:  say 'F'

    testl $(1 << 26), features
    jz 1f
    xorl %ecx, %ecx
    xgetbv
    cmpl xcr0, %eax
    je 1f
    incw %bp
1:  say 'X'

    is 0xC0000081, 0x00230010, 0
    is 0xC0000082, 0xFFFFFFFF, 0x80001000
    is 0xC0000102, 0xFFFFFFFF, 0x80003000
    is 0x176, 0, 0x6800
    is 0x277, 0x00070105, 0x00070106
    say 'M'
    is 0x2FF, 0, 0xC06
    is 0x202, 0, 0x80000000
    is 0x203, 0xF, 0x80000800
    say 'Q'
    is 0x40000000, 0x00010203, 0x04050607
    is 0x40000092, 0, 0x100E3
    say 'H'

    xorl %eax, %eax
    cpuid
    cmpl $0x756E6547, %ebx              /* "Genu" */
    jne 1f
    movl %dr0, %eax
    cmpl $0x12345678, %eax
    je 1f
    incw %bp
1:  say 'D'

    rdtsc                               /* later than before, by less than 2^36 */
    subl before, %eax
    sbbl before + 4, %edx
    cmpl $0x10, %edx
    jb 1f
    incw %bp
1:  movl before + 4, %eax
    shrl $28, %eax
    cmpl $1, %eax                       /* the owner's 2^60 */
    je 1f
    incw %bp
1:  say 'T'

    sti
    nop
    nop
    cli
    cmpb $1, got41
    je 1f
    incw %bp
1:  say 'V'
    rdtsc
    movl %edx, %ebx
    addl $8, %ebx                       /* 2^35 more at most */
    sti
1:  cmpb $1, got40
    je 2f
    pause
    rdtsc
    cmpl %ebx, %edx
    jb 1b
    incw %bp
2:  cli
    movl fired, %eax                    /* not before it was due, but for 2^24 of rounding */
    movl fired + 4, %edx
    addl $0x1000000, %eax
    adcl $0, %edx
    subl due, %eax
    sbbl due + 4, %edx
    jnc 1f
    incw %bp
1:
    say 'A'
    outb %al, $0x80
    hlt

/* The letter in %al if %bp is 0, '-' if not; %bp is 0 then. */
report:
    testw %bp, %bp
    jz 1f
    movb $'-', %al
1:  outb %al, $0xE9
    xorw %bp, %bp
    ret

requested:
    movb $1, got41
    jmp eoi
deadline:
    pushl %eax
    pushl %edx
    rdtsc
    movl %eax, fired
    movl %edx, fired + 4
    popl %edx
    popl %eax
    movb $1, got40
eoi:
    pushl %eax
    pushl %ecx
    pushl %edx
    movl $0x80B, %ecx
    xorl %eax, %eax
    xorl %edx, %edx
    wrmsr
    popl %edx
    popl %ecx
    popl %eax
    iret

    .balign 16
pattern:
    .long 0x01020304, 0x15161718, 0x292A2B2C, 0x3D3E3F40
held:
    .long 0, 0, 0, 0
before:
    .long 0, 0
due:
    .long 0, 0
fired:
    .long 0, 0
features:
    .long 0
xcr0:
    .long 0
mxcsr:
    .long 0x7FA0                        /* round to zero, an invalid flag */
number:
    .long 0
got40:
    .byte 0
got41:
    .byte 0
