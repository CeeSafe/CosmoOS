/*
 * sim_iwm.h - The registers of test_iwm.c's simulated chip, which host.mk's
 * sed calls in place of the Intel Wi-Fi driver's accessors (the first argument
 * is the driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_IWM_H
#define COSMO_HOST_SIM_IWM_H

#include <stdint.h>

uint32_t sim_rd32(const void *a, uint64_t off);
void sim_wr32(const void *a, uint64_t off, uint32_t v);
void sim_wr8(const void *a, uint64_t off, uint8_t v);

#endif
