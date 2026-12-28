/*
 * guest_nmi.S - Real-mode guest: NMIs and the interrupt window (VIRT-22,
 * hv-guest-nmi; docs/kernel-services/virtualization/testing.md). Loaded at
 * 0x1000, in a VM with the irqchip. One character to port 0xE9 each:
 *
 *   'N'  three times: an NMI the guest sends itself
 *   'a'  the handler of a fourth, after it sent a fifth
 *   'b'  the same handler, some exits later: the fifth is held until its IRET
 *   'c'  the fifth
 *   'd'  the code they came to
 *   'w'  an instruction after STI, where an interrupt was requested with IF
 *        clear and then held back by the TPR
 *   'V'  that interrupt, once the TPR lets it
 *   't'  a timer, which ends a halt in an NMI's handler, with another waiting
 *   'h'  after that halt; 'H' if it ended before the timer came
 *   out 0x80
 */
    .code16
    .globl _start

.macro set msr, lo
    movl $\msr, %ecx
    xorl %edx, %edx
    movl $\lo, %eax
    wrmsr
.endm

.macro say ch
    movb $\ch, %al
    outb %al, $0xE9
.endm

.macro nmi                              /* to this vCPU, APIC 0 */
    set 0x830, 0x4400
.endm

_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw $handler, 2 * 4
    movw %ax, 2 * 4 + 2
    movw $vector, 0x41 * 4
    movw %ax, 0x41 * 4 + 2
    movw $timer, 0x42 * 4
    movw %ax, 0x42 * 4 + 2
    set 0x1B, 0xFEE00D00                /* x2APIC */
    set 0x80F, 0x1FF

    nmi
    xorl %eax, %eax
    cpuid
    nmi
    xorl %eax, %eax
    cpuid
    nmi
    xorl %eax, %eax
    cpuid
    movw $1, nest
    nmi
    xorl %eax, %eax
    cpuid                               /* an exit: the fifth can come */
    say 'd'

    set 0x83F, 0x41                     /* the window is asked for, */
    set 0x808, 0x50                     /* and has nothing to wait for */
    sti
    nop
    nop
    say 'w'
    set 0x808, 0
    nop
    cli
    movw $3, nest
    nmi
    xorl %eax, %eax
    cpuid
    xorl %eax, %eax
    cpuid                               /* the one that waited came by now */
    outb %al, $0x80
1:  hlt
    jmp 1b

handler:
    pushal
    cmpw $3, nest
    je 4f
    ja 3f                               /* the one that waited */
    cmpw $1, nest
    je 1f
    ja 2f
    say 'N'
    jmp 3f
1:  incw nest
    nmi
    say 'a'
    xorl %eax, %eax
    cpuid
    say 'b'
    jmp 3f
2:  say 'c'
3:  popal
    iretw

4:  incw nest
    nmi
    set 0x83E, 0xB                      /* the timer: once, undivided */
    set 0x832, 0x42
    set 0x838, 0x100000
    movb $'H', %bl
    sti
    hlt
    cli
    movb %bl, %al
    outb %al, $0xE9
    jmp 3b

timer:
    pushal
    say 't'
    set 0x80B, 0
    popal
    movb $'h', %bl
    iretw

vector:
    pushal
    say 'V'
    set 0x80B, 0
    popal
    iretw

nest:
    .word 0
