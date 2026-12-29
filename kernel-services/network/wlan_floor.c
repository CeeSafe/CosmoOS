/* wlan_floor.c - What Wi-Fi (wlan.cee) keeps in C: its exports to the adapters' drivers, which are modules. */
#include <kernel/module.h>
#include <kernel/wlan.h>
EXPORT_SYMBOL(wlan_register);
EXPORT_SYMBOL(wlan_unregister);
EXPORT_SYMBOL(wlan_address);
EXPORT_SYMBOL(wlan_rx);
EXPORT_SYMBOL(wlan_scan_done);
