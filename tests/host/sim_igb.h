/*
 * sim_igb.h - The registers of test_igb.c's simulated device, which
 * host.mk's sed calls in place of the igb driver's accessors (the first
 * argument is the driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_IGB_H
#define COSMO_HOST_SIM_IGB_H

#include <stdint.h>

uint32_t sim_rd32(const void *a, uint64_t off);
void sim_wr32(const void *a, uint64_t off, uint32_t v);

#endif
