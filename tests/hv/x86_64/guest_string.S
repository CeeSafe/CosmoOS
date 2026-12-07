/*
 * guest_string.S - Real-mode guest: INS/OUTS, one element at a time
 * (docs/kernel-services/virtualization/testing.md; roadmap C1, VIRT-2). Loaded
 * at 0x1000.
 *
 *   rep outsb with CX 0: no element, and the guest goes on (it would exit at the
 *       same instruction forever if RIP did not pass it)
 *   rep outsb "STR" forward to 0xE9 (the kernel's console device: done in the kernel)
 *   rep outsb "ab" backward (DF set) to 0xE9: "ba"
 *   rep insb 2 bytes from port 0x80, which no device claims: each element exits to
 *       the owner, whose value lands in the buffer
 *   rep outsb those 2 bytes to 0xE9
 *   hlt
 *
 * The console then holds "STRba" and the owner's two bytes.
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7000, %sp
    movw $0xE9, %dx

    cld
    movw $msg, %si
    xorw %cx, %cx
    rep outsb                          /* nothing: CX is 0 */
    movw $msg, %si
    movw $3, %cx
    rep outsb

    std
    movw $msg2 + 1, %si
    movw $2, %cx
    rep outsb
    cld

    movw $buf, %di
    movw $2, %cx
    movw $0x80, %dx
    rep insb

    movw $buf, %si
    movw $2, %cx
    movw $0xE9, %dx
    rep outsb
    hlt
1:  hlt
    jmp 1b

msg:
    .ascii "STR"
msg2:
    .ascii "ab"
buf:
    .byte 0, 0
