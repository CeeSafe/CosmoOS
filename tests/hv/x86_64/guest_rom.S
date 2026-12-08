/*
 * guest_rom.S - A guest whose memory its owner protects page by page
 * (roadmap 2.0 VM5, hv-mem-protect: SYS_vm_mem_protect, what a NOR flash
 * needs). Loaded at 0x1000 and started in flat protected mode, no paging.
 *
 * The test fills guest-physical 0x9000 with 0x4D4F5221 and puts a RET at
 * 0x9010, then makes the page read and execute only. The guest reads it,
 * calls into it, and writes it: the write comes to the owner, which takes
 * the page away; the next read comes to the owner too (it answers
 * 0xCAFEF00D) and gives the page back whole. The write never landed.
 *
 * Each check prints a letter to port 0xE9; a wrong value prints 'X' and
 * halts. Expected: "abcde".
 */
    .code32
    .globl _start

.macro say ch
    movb $\ch, %al
    outb %al, $0xE9
.endm

.macro expect reg, val, ch
    cmpl $\val, \reg
    jne fail
    say \ch
.endm

_start:
    movl 0x9000, %ebx                   /* read-only: memory, no exit */
    expect %ebx, 0x4D4F5221, 'a'
    movl $0x9010, %eax
    call *%eax                          /* fetched from the read-only page */
    say 'b'
    movl $0x11223344, 0x9000            /* the owner's: it unmaps the page */
    movl 0x9004, %ecx                   /* the owner's: 0xCAFEF00D, then the page is back */
    expect %ecx, 0xCAFEF00D, 'c'
    movl $0x55667788, 0x9008            /* writable again: memory */
    movl 0x9008, %edx
    expect %edx, 0x55667788, 'd'
    movl 0x9000, %ebx                   /* the refused write did not land */
    expect %ebx, 0x4D4F5221, 'e'
    hlt
fail:
    say 'X'
1:  hlt
