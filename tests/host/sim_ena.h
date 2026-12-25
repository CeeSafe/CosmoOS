/*
 * sim_ena.h - The registers of test_ena.c's simulated device, which host.mk's
 * sed calls in place of the driver's accessors (the first argument is the
 * driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_ENA_H
#define COSMO_HOST_SIM_ENA_H

#include <stdint.h>

uint32_t sim_rd32(const void *a, uint64_t off);
void sim_wr32(const void *a, uint64_t off, uint32_t v);

#endif
