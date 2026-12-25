/*
 * sim_vmxnet3.h - The registers of test_vmxnet3.c's simulated device, which
 * host.mk's sed calls in place of the vmxnet3 driver's accessors (the first
 * argument is the driver's own state, unused).
 */

#ifndef COSMO_HOST_SIM_VMXNET3_H
#define COSMO_HOST_SIM_VMXNET3_H

#include <stdint.h>

uint32_t sim_rd32(const void *a, uint64_t off);
void sim_wr32(const void *a, uint64_t off, uint32_t v);

#endif
