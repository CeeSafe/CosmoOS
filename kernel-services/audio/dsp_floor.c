/* dsp_floor.c - What sound (dsp.cee) keeps in C: its exports to the cards' drivers, which are modules. */
#include <kernel/dsp_types.h>
#include <kernel/module.h>
EXPORT_SYMBOL(dsp_register);
EXPORT_SYMBOL(dsp_unregister);
EXPORT_SYMBOL(dsp_moved);
