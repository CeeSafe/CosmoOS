/*
 * guest_smp_pio.S - Real-mode guest run by two vCPUs of one VM at once
 * (roadmap C1, VIRT-3). Loaded at 0x1000; both vCPUs start here. Each reads
 * its own index (CPUID 1 EBX[31:24], the vCPU's index) and writes 2000
 * doublewords to port 0x90, a kernel device model that checks them:
 *
 *   bit 31      the vCPU's index
 *   bits 30:16  ESI, the iterations this vCPU has done (0 to 1999), counted
 *               apart from the loop
 *   bits 15:0   CX, the loop count (2000 down to 1)
 *
 * so the device can tell a write the guest made that never reached it (ESI
 * skips) from a loop count disturbed under the guest (CX skips, ESI does not).
 * ESI ends at 2000, which the test reads back.
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movl $1, %eax
    cpuid
    shrl $24, %ebx
    shll $31, %ebx                     /* ebx: the index in bit 31 */
    xorl %esi, %esi
    movw $2000, %cx
    movw $0x90, %dx
1:  movl %esi, %eax
    shll $16, %eax
    orl %ebx, %eax
    movzwl %cx, %edi
    orl %edi, %eax
    outl %eax, %dx
    incl %esi
    loop 1b
    hlt
2:  hlt
    jmp 2b
