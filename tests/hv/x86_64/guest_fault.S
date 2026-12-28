/*
 * guest_fault.S - The exceptions that a host must see (VIRT-22,
 * hv-guest-fault; docs/kernel-services/virtualization/testing.md). Loaded
 * at 0x1000, entered in real mode.
 *
 *   'S'  one instruction with TF set: #DB, and DR6 says a single step (BS);
 *        's' if it does not, and the guest halts: that host does not see a
 *        #DB, and what follows could keep its CPU for good
 *   'P'  a fault in the shadow of a MOV to SS with TF set (RDPMC's #GP):
 *        its entry failed under VMX
 *   'G'  ring 3 reads DR0: #GP; 'g' if it may
 *
 * Then ring 3 with alignment checks on, a stack at an odd address, and a
 * #AC gate to ring 3 code: a push is #AC, whose own frame goes to the same
 * odd stack, which is #AC again, with no end. On a CPU that checks a
 * frame's alignment nothing more is printed and no instruction ends: ESP
 * and EIP stay. One that does not prints 'D' from the handler, and one
 * with no alignment checks (QEMU's) 'N' after the push; then an I/O exit
 * (port 0x80).
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw $debug, 1 * 4                  /* the real-mode vector table */
    movw %ax, 1 * 4 + 2
    movw $shadowed, 13 * 4
    movw %ax, 13 * 4 + 2
    xorl %eax, %eax
    movl %eax, %dr6
    pushfw
    popw %ax
    orw $0x100, %ax                     /* TF */
    pushw %ax
    popfw
    nop                                 /* #DB after this one */
    pushfw
    popw %ax
    orw $0x100, %ax
    pushw %ax
    xorw %ax, %ax
    popfw
    movw %ax, %ss
    rdpmc

    cli
    lgdtl gdtr
    lidtl idtr
    movl %cr0, %eax
    orl $0x40001, %eax                  /* AM, PE */
    movl %eax, %cr0
    ljmpl $0x08, $protected

debug:
    movl %dr6, %eax
    movb $'S', %bl
    testl $0x4000, %eax                 /* BS */
    jnz 1f
    movb $'s', %al
    outb %al, $0xE9
    hlt
1:  movb %bl, %al
    outb %al, $0xE9
    movw %sp, %bp
    andw $0xFEFF, 4(%bp)                /* TF off in the saved flags */
    iretw

shadowed:
    movb $'P', %al
    outb %al, $0xE9
    movw %sp, %bp
    andw $0xFEFF, 4(%bp)
    addw $2, (%bp)                      /* past RDPMC */
    iretw

    .code32
protected:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $0x7000, %esp
    pushl $0x23                         /* SS */
    pushl $0x6800                       /* ESP */
    pushl $0x3002                       /* IOPL 3 */
    pushl $0x1B                         /* CS */
    pushl $ring3
    iretl

ring3:
    movb $'g', %al
    movl %dr0, %ebx
    jmp 1f
privileged:
    movb $'G', %al
1:  outb %al, $0xE9
    movl $0x6800, %esp
    pushl $0x43002                      /* AC, IOPL 3 */
    popfl
    movl $0x6801, %esp
    pushl $0                            /* #AC */
    movb $'N', %al
    jmp 2f

alignment:
    movb $'D', %al
2:  outb %al, $0xE9
    outb %al, $0x80
3:  jmp 3b

    .balign 8
gdt:
    .quad 0
    .quad 0x00CF9B000000FFFF            /* 08: ring 0 code */
    .quad 0x00CF93000000FFFF            /* 10: ring 0 data */
    .quad 0x00CFFB000000FFFF            /* 18: ring 3 code */
    .quad 0x00CFF3000000FFFF            /* 20: ring 3 data */
gdtr:
    .word gdtr - gdt - 1
    .long gdt
    .balign 8
idt:
    .fill 13, 8, 0
    .word privileged                    /* 13, #GP: as the next */
    .word 0x1B
    .word 0xEE00
    .word 0
    .fill 3, 8, 0
    .word alignment                     /* 17, #AC: a 32-bit interrupt gate, DPL 3, to ring 3 code */
    .word 0x1B
    .word 0xEE00
    .word 0
idtr:
    .word idtr - idt - 1
    .long idt
