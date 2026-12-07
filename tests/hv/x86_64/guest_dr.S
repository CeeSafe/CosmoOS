/*
 * guest_dr.S - Real-mode guest: the debug registers, RDPMC, WBINVD and RDTSCP
 * (docs/kernel-services/virtualization/testing.md; roadmap C1). Loaded at 0x1000.
 * Writes to port 0xE9, in order:
 *
 *   mov to/from DR0  -> '1' when the value written reads back, else '0'
 *   mov to/from DR7  -> '1' when 0x401 reads back as 0x401 (bit 10 is fixed), else '0'
 *   rdpmc            -> 'G' from the #GP handler: no PMU is offered to a guest
 *   wbinvd           -> 'W' after it: a no-op for the guest
 *   rdtscp           -> run only when CPUID 0x80000001 EDX[27] says the guest has it
 *                       (QEMU's qemu64 has not); 'T' after it, or 'U' from the #UD
 *                       handler if the backend withholds what CPUID offers
 *   hlt
 *
 * The #UD and #GP handlers print, then step over the faulting instruction
 * (rdpmc 2 bytes, rdtscp 3) by advancing the saved IP.
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw $ud_handler, 0x18     /* IVT[6].offset: #UD */
    movw $0, 0x1A
    movw $gp_handler, 0x34     /* IVT[13].offset: #GP */
    movw $0, 0x36

    movl $0x12345678, %eax
    movl %eax, %dr0
    xorl %ebx, %ebx
    movl %dr0, %ebx
    movb $'0', %al
    cmpl $0x12345678, %ebx
    jne 1f
    movb $'1', %al
1:  outb %al, $0xE9

    movl $0x401, %eax
    movl %eax, %dr7
    xorl %ebx, %ebx
    movl %dr7, %ebx
    movb $'0', %al
    cmpl $0x401, %ebx
    jne 1f
    movb $'1', %al
1:  outb %al, $0xE9
    xorl %eax, %eax
    movl %eax, %dr7            /* breakpoints off again */

    xorl %ecx, %ecx
    rdpmc                      /* #GP: the handler prints 'G' and skips it */

    wbinvd
    movb $'W', %al
    outb %al, $0xE9

    movl $0x80000001, %eax
    cpuid
    btl $27, %edx              /* RDTSCP offered? */
    jnc 2f
    rdtscp                     /* #UD (handler prints 'U') where it is withheld */
2:  movb $'T', %al
    outb %al, $0xE9
    hlt
1:  hlt
    jmp 1b

gp_handler:
    pushw %bp
    movw %sp, %bp
    addw $2, 2(%bp)            /* the saved IP: past rdpmc (0F 33) */
    pushw %ax
    movb $'G', %al
    outb %al, $0xE9
    popw %ax
    popw %bp
    iretw

ud_handler:
    pushw %bp
    movw %sp, %bp
    addw $3, 2(%bp)            /* past rdtscp (0F 01 F9) */
    pushw %ax
    movb $'U', %al
    outb %al, $0xE9
    popw %ax
    popw %bp
    iretw
