/* firmware_floor.c - What firmware.cee keeps in C: its exports to the drivers, which are modules. */
#include <kernel/firmware.h>
#include <kernel/module.h>
EXPORT_SYMBOL(firmware_load);
EXPORT_SYMBOL(firmware_release);
