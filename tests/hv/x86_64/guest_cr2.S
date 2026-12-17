/*
 * guest_cr2.S - Real-mode guest: CR2 across exits (part of hv-guest-dr;
 * docs/kernel-services/virtualization/testing.md). Loaded at 0x1000.
 * Writes CR2 = 0x5A5A1000 and exits (a write to port 0x80), where the owner
 * reads it and writes another; then writes the CR2 it finds to port 0x80.
 */
    .code16
    .globl _start
_start:
    movl $0x5A5A1000, %eax
    movl %eax, %cr2
    outb %al, $0x80
    movl %cr2, %eax
    outl %eax, $0x80
    hlt
