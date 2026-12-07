/*
 * guest_evchan.S - Real-mode guest of hv-guest-evchan (roadmap 2.0 VM0).
 * Loaded at 0x1000. Rings a doorbell (a write to port 0x92, an ioevent: no
 * exit), then halts with interrupts on; the test signals an irqfd for
 * vector 0x41 and runs it again. The handler writes 'E' to 0xE9 and halts
 * with interrupts off.
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw $handler, 0x104       /* IVT[0x41].offset */
    movw $0, 0x106
    movb $1, %al
    outb %al, $0x92            /* the doorbell */
    sti
1:  hlt
    jmp 1b

handler:
    movb $'E', %al
    outb %al, $0xE9
    cli
2:  hlt
    jmp 2b
