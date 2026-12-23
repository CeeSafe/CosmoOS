/*
 * guest_wfi.S - The simplest EL2 guest
 * (docs/kernel-services/virtualization/testing.md).
 * Loaded at guest-physical 0x1000, entered at EL1 with the MMU off.
 *
 *   loop: wfi (WFI exit; the manager sees the guest with nothing to do)
 *         x0 = x0 + 1, so a re-entry can be checked
 *
 * A guest must not count its WFIs. One that would not wait -- an interrupt
 * is pending, the host's own included -- is a no-op and does not exit.
 */
    .text
    .globl _start
_start:
1:  wfi
    add x0, x0, #1
    b 1b
