/*
 * guest_smp_pio.S - Real-mode guest run by two vCPUs of one VM at once
 * (roadmap C1, VIRT-3). Loaded at 0x1000; both vCPUs start here. Each reads
 * its own index (CPUID 1 EBX[31:24], the vCPU's index) and writes it 2000
 * times to port 0x90, a kernel device model that counts the writes of each.
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movl $1, %eax
    cpuid
    shrl $24, %ebx                     /* bl: this vCPU's index */
    movw $2000, %cx
    movw $0x90, %dx
1:  movb %bl, %al
    outb %al, %dx
    loop 1b
    hlt
2:  hlt
    jmp 2b
