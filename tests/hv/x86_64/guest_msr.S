/*
 * guest_msr.S - Real-mode guest: MSR and XCR0 values that a CPU refuses
 * (VIRT-16, hv-guest-msr; docs/kernel-services/virtualization/testing.md).
 * The host puts the SYSCALL MSRs, KERNEL_GS_BASE, TSC_AUX and XCR0 into the
 * CPU around each entry: a value it took from the guest unchecked stopped
 * it. Loaded at 0x1000. Each check writes a good value, then a bad one,
 * which must be #GP and leave the good one; one character to port 0xE9 per
 * check, its letter when it holds and '-' when it does not:
 *
 *   'L' 'C' 'K'  LSTAR, CSTAR, KERNEL_GS_BASE: not canonical
 *   'F' 'G'      FS_BASE, GS_BASE: not canonical
 *   'S' 'I'      SYSENTER_ESP, SYSENTER_EIP: not canonical
 *   'T'          STAR: a bit of the low half, on an Intel CPU (AMD's takes it)
 *   'M' 'A'      SFMASK, TSC_AUX: bits above 31 (TSC_AUX: only the bad one)
 *   'P'          PAT: a type that does not exist
 *   'X'          XCR0: x87 and SSE are taken; without x87, and the opmasks
 *                without the rest of AVX-512, are not
 *   hlt
 *
 * The bad addresses are not canonical at 57 bits either (LA57).
 */
    .code16
    .globl _start

/* %bp counts the #GPs taken. */
.macro bad msr, hi, lo
    xorw %bp, %bp
    movl $\msr, %ecx
    movl $\hi, %edx
    movl $\lo, %eax
    wrmsr
    cmpw $1, %bp
.endm

.macro refuses msr, goodhi, goodlo, hi, lo, ch
    movl $\msr, %ecx
    movl $\goodhi, %edx
    movl $\goodlo, %eax
    wrmsr
    bad \msr, \hi, \lo
    jne 2f
    rdmsr
    cmpl $\goodhi, %edx
    jne 2f
    cmpl $\goodlo, %eax
2:  movb $\ch, %al
    call report
.endm

_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw $gp, 13 * 4                    /* the real-mode vector table */
    movw %ax, 13 * 4 + 2

    refuses 0xC0000082, 0xFFFFFFFF, 0x80001000, 0x80000000, 0, 'L'
    refuses 0xC0000083, 0xFFFFFFFF, 0x80002000, 0x7FFFFFFF, 0, 'C'
    refuses 0xC0000102, 0xFFFFFFFF, 0x80003000, 0x80000000, 0, 'K'
    refuses 0xC0000100, 0, 0x4000, 0x01000000, 0, 'F'
    refuses 0xC0000101, 0, 0x5000, 0x01000000, 0, 'G'
    refuses 0x175, 0, 0x6000, 0x80000000, 0, 'S'
    refuses 0x176, 0, 0x6800, 0x80000000, 0, 'I'
    refuses 0xC0000084, 0, 0x47700, 1, 0, 'M'
    xorl %eax, %eax
    cpuid
    cmpl $0x756E6547, %ebx              /* "Genu" */
    je 5f
    cmpw %ax, %ax
    movb $'T', %al
    call report
    jmp 6f
5:  refuses 0xC0000081, 0x00230010, 0, 0x00230010, 1, 'T'
6:
    bad 0xC0000103, 1, 0
    movb $'A', %al
    call report
    refuses 0x277, 0x00070105, 0x00070106, 0x00070105, 0x00070102, 'P'

    movl $1, %eax
    cpuid
    testl $(1 << 26), %ecx              /* XSAVE */
    jz 3f
    movl %cr4, %eax
    orl $(1 << 18), %eax                /* OSXSAVE */
    movl %eax, %cr4
    xorw %bp, %bp
    xorl %ecx, %ecx
    xorl %edx, %edx
    movl $3, %eax                       /* x87, SSE */
    xsetbv
    testw %bp, %bp
    jnz 4f
    movl $2, %eax                       /* SSE alone */
    xsetbv
    movl $0x27, %eax                    /* x87, SSE, AVX, opmasks */
    xsetbv
    cmpw $2, %bp
    jmp 4f
3:  cmpw %ax, %ax
4:  movb $'X', %al
    call report
    hlt

/* The letter in %al if ZF is set, '-' if not. */
report:
    je 1f
    movb $'-', %al
1:  outb %al, $0xE9
    ret

/* #GP: count it and step over the instruction, WRMSR (0F 30) or XSETBV
 * (0F 01 D1). Real mode pushes no error code. */
gp:
    incw %bp
    pushw %bx
    pushw %bp
    movw %sp, %bp
    movw 4(%bp), %bx                    /* the faulting IP */
    addw $2, 4(%bp)
    cmpb $0x01, 1(%bx)
    jne 1f
    incw 4(%bp)
1:  popw %bp
    popw %bx
    iret
