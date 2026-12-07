/*
 * guest_msi.S - Real-mode guest taking an MSI (roadmap 2.0 VM0; hv-guest-msi).
 * Loaded at 0x1000. Installs a handler for vector 0x40 and halts with
 * interrupts on; the test sends an MSI for vector 0x40 to vCPU 0 and runs it
 * again. The handler writes 'M' to port 0xE9 and halts with interrupts off.
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw $handler, 0x100       /* IVT[0x40].offset */
    movw $0, 0x102
    sti
1:  hlt                        /* the run ends here; the next one takes the MSI */
    jmp 1b

handler:
    movb $'M', %al
    outb %al, $0xE9
    cli
2:  hlt
    jmp 2b
