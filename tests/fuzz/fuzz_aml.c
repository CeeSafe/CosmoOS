/*
 * fuzz_aml.c - The AML interpreter (drivers/acpi/aml.cee) on any bytes: a table loads whole or in part, and every
 * method that it then has runs to its end or to an error. The machine answers zeros. Nothing may be read past the
 * table, held after a run, or left allocated after a reset.
 */

#include "fuzz.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "../host/aml/limits.h"
#include "../host/aml/machine.h"
#include "../host/aml/ops.h"
#include "../host/aml/power.h"

int aml_reset(bool wide);
int aml_load(const uint8_t *body, uint32_t length);
uint32_t aml_find(uint32_t scope, const char *path);
uint32_t aml_child(uint32_t n);
uint32_t aml_next(uint32_t n);
uint32_t aml_parent(uint32_t n);
uint32_t aml_node_kind(uint32_t n);
uint32_t aml_evaluate(uint32_t n, const uint64_t *args, uint32_t nargs);
void aml_drop(uint32_t i);
void *kmalloc(size_t size, unsigned flags);
void kfree(void *p);

static long g_allocations;
static uint64_t g_time;
static int g_lock;

void *kmalloc(size_t size, unsigned flags)
{
    FUZZ_ASSERT(size <= 4u << 20);
    g_allocations++;
    return flags & 1 ? calloc(1, size) : malloc(size);
}

void kfree(void *p)
{
    if (p != NULL)
        g_allocations--;
    free(p);
}

int aml_hw_read(uint32_t space, uint64_t a, uint32_t bits, uint64_t *v)
{
    (void)a;
    FUZZ_ASSERT(bits == 8 || bits == 16 || bits == 32 || bits == 64);
    *v = 0;
    return space > 2 ? -7 : 0;
}

int aml_hw_write(uint32_t space, uint64_t a, uint32_t bits, uint64_t v)
{
    (void)a;
    FUZZ_ASSERT(bits == 64 || v >> bits == 0);
    return space > 2 ? -7 : 0;
}

void aml_hw_sleep(uint64_t ms) { g_time += ms * 10000; }
void aml_hw_stall(uint64_t us) { g_time += us * 10; }
uint64_t aml_hw_time(void) { return g_time += 50000000; }   /* a run without an end is over soon */

bool aml_hw_global_lock(bool take)
{
    g_lock += take ? 1 : -1;
    FUZZ_ASSERT(g_lock >= 0);
    return true;
}

void aml_hw_notify(uint32_t node, uint64_t value) { (void)node; (void)value; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint64_t args[7] = { 5, 1, 2, 3, 4, 5, 6 };
    if (size < 1)
        return 0;
    aml_reset(data[0] & 1);
    aml_load(data + 1, (uint32_t)size - 1);
    FUZZ_ASSERT(g_lock == 0);
    uint32_t root = aml_find(0, "\\"), n = root;
    for (int left = 64; n != 0 && left != 0;) {
        if (aml_node_kind(n) == 8) {
            aml_drop(aml_evaluate(n, args, 7));
            FUZZ_ASSERT(g_lock == 0);
            left--;
        }
        uint32_t to = aml_child(n);
        while (to == 0 && n != root) {
            to = aml_next(n);
            n = aml_parent(n);
        }
        n = to;
    }
    aml_reset(true);
    FUZZ_ASSERT(g_allocations <= 3);
    return 0;
}

size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    static const struct { const unsigned char *table; size_t n; } from[] = {
        { aml_ops, sizeof(aml_ops) }, { aml_limits, sizeof(aml_limits) },
        { aml_machine, sizeof(aml_machine) }, { aml_power, sizeof(aml_power) },
    };
    if (i >= 4 || from[i].n - 35 > cap)
        return 0;
    buf[0] = 1;
    memcpy(buf + 1, from[i].table + 36, from[i].n - 36);
    return from[i].n - 35;
}
