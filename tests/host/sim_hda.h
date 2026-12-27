/*
 * sim_hda.h - The registers of test_sound.c's simulated controller, which
 * host.mk's sed calls in place of the hda driver's accessors (the first
 * argument is the driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_HDA_H
#define COSMO_HOST_SIM_HDA_H

#include <stdint.h>

uint32_t sim_rd8(const void *a, uint64_t off);
uint32_t sim_rd16(const void *a, uint64_t off);
uint32_t sim_rd32(const void *a, uint64_t off);
void sim_wr8(const void *a, uint64_t off, uint32_t v);
void sim_wr16(const void *a, uint64_t off, uint32_t v);
void sim_wr32(const void *a, uint64_t off, uint32_t v);

#endif
