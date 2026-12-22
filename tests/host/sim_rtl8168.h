/*
 * sim_rtl8168.h - The registers of test_rtl8168.c's simulated device, which
 * host.mk's sed calls in place of the RTL8168 driver's accessors (the first
 * argument is the driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_RTL8168_H
#define COSMO_HOST_SIM_RTL8168_H

#include <stdint.h>

uint32_t sim_rd32(const void *a, uint64_t off);
uint16_t sim_rd16(const void *a, uint64_t off);
uint8_t sim_rd8(const void *a, uint64_t off);
void sim_wr32(const void *a, uint64_t off, uint32_t v);
void sim_wr16(const void *a, uint64_t off, uint16_t v);
void sim_wr8(const void *a, uint64_t off, uint8_t v);

#endif
