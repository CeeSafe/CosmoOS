/*
 * sim_gve.h - The registers and doorbells of test_gve.c's simulated device,
 * which host.mk's sed calls in place of the driver's accessors (the first
 * argument is the driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_GVE_H
#define COSMO_HOST_SIM_GVE_H

#include <stdint.h>

uint32_t sim_rd32(const void *a, uint64_t off);
void sim_wr32(const void *a, uint64_t off, uint32_t v);
void sim_wr8(const void *a, uint64_t off, uint8_t v);
void sim_wd32(const void *a, uint64_t off, uint32_t v);   /* BAR2 */

#endif
