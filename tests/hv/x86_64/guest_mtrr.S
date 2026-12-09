/*
 * guest_mtrr.S - Real-mode guest: the MTRRs a guest sees (roadmap 2.0 VM5,
 * hv-guest-mtrr; docs/kernel-services/virtualization/testing.md). UEFI's
 * CpuDxe sets a cache type only where MTRRs exist, and OVMF's runtime MMIO
 * (the host's variable service) needs one. Loaded at 0x1000. Writes one
 * character to port 0xE9 per check, its letter when the check holds and '-'
 * when it does not:
 *
 *   'M'  cpuid 1 EDX[12]: MTRRs present
 *   'C'  rdmsr 0xFE (MTRRcap): 8 variable ranges, fixed ranges, WC (0x508)
 *   'D'  MTRRdefType 0xC06 (enabled, fixed enabled, write-back) reads back
 *   'V'  variable range 0: base 0x80000000 UC and mask 0xF80000800 read back
 *   'F'  fixed range 0x250: 0x0606060606060606 reads back
 *   'Z'  variable range 7's base reads 0 (nothing written there)
 *   hlt
 */
    .code16
    .globl _start

.macro check ch
    movb $\ch, %al
    je 1f
    movb $'-', %al
1:  outb %al, $0xE9
.endm

_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp

    movl $1, %eax
    cpuid
    testl $(1 << 12), %edx
    setnz %bl
    cmpb $1, %bl
    check 'M'

    movl $0xFE, %ecx
    rdmsr
    cmpl $0x508, %eax
    jne 2f
    cmpl $0, %edx
2:  check 'C'

    movl $0x2FF, %ecx
    movl $0xC06, %eax
    xorl %edx, %edx
    wrmsr
    xorl %eax, %eax
    rdmsr
    cmpl $0xC06, %eax
    check 'D'

    movl $0x200, %ecx                  /* PhysBase0 */
    movl $0x80000000, %eax
    xorl %edx, %edx
    wrmsr
    movl $0x201, %ecx                  /* PhysMask0 */
    movl $0x80000800, %eax
    movl $0xF, %edx
    wrmsr
    movl $0x200, %ecx
    rdmsr
    cmpl $0x80000000, %eax
    jne 2f
    movl $0x201, %ecx
    rdmsr
    cmpl $0x80000800, %eax
    jne 2f
    cmpl $0xF, %edx
2:  check 'V'

    movl $0x250, %ecx
    movl $0x06060606, %eax
    movl %eax, %edx
    wrmsr
    xorl %eax, %eax
    xorl %edx, %edx
    rdmsr
    cmpl $0x06060606, %eax
    jne 2f
    cmpl $0x06060606, %edx
2:  check 'F'

    movl $0x20E, %ecx                  /* PhysBase7 */
    rdmsr
    orl %edx, %eax
    cmpl $0, %eax
    check 'Z'
    hlt
