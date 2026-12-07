/*
 * ceesafe_panic.c - CeeSafe's panic hook in the loader, as kernel/ceesafe/ceesafe_panic.c is the kernel's: a check
 * that fails in the loader's CeeSafe (display_pick.cee) stops the boot here with CeeSafe's reason, never a read past
 * what was checked. The floor (scripts/cee-share.py's FLOOR; the CeeSafe rule's point 3, CeeSafe's runtime shim).
 */

#include "loader.h"

#include "ceesafe/rt.h"

_Noreturn void ceesafe_panic(cee_panic_kind kind, cee_loc loc)
{
    (void)loc;
    die(ceesafe_panic_reason(kind), EFI_LOAD_ERROR);
}
