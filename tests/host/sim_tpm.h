/*
 * sim_tpm.h - The registers of test_tpm.c's simulated chip, which host.mk's sed calls in place of the driver's
 * accessors.
 */

#ifndef COSMO_HOST_SIM_TPM_H
#define COSMO_HOST_SIM_TPM_H

#include <stdint.h>

uint8_t sim_rd8(uint64_t at);
uint32_t sim_rd32(uint64_t at);
void sim_wr8(uint64_t at, uint8_t v);
void sim_wr32(uint64_t at, uint32_t v);

#endif
