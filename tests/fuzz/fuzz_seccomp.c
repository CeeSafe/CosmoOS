/*
 * fuzz_seccomp.c - the filters a program puts on its calls (kernel/syscall/seccomp.cee) under fuzzing. The first 64
 * bytes are the call a filter sees, the rest the filter. An accepted one is run here a second time, by a slow reader
 * that proves each step stays inside the program, its data and its scratch words, reads no scratch word before it is
 * written and divides by nothing that is zero: both must give one answer.
 */

#include "fuzz.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

bool seccomp_try(const uint64_t *code, size_t n, uint16_t *ways, const uint32_t *data, uint32_t *out);

/* What seccomp.cee asks of the kernel for a thread's filters: no program is given to one here. */
#define UNUSED_HERE(name) \
    void name(void);      \
    void name(void) { abort(); }
UNUSED_HERE(arch_percpu_get)
UNUSED_HERE(arch_user_regs_from_syscall)
UNUSED_HERE(arch_user_regs_pc)
UNUSED_HERE(copy_from_user)
UNUSED_HERE(kfree)
UNUSED_HERE(kmalloc)
UNUSED_HERE(process_check_kill)
UNUSED_HERE(process_current)
UNUSED_HERE(process_kill)
UNUSED_HERE(process_thread_exit)
UNUSED_HERE(signal_send_thread)
UNUSED_HERE(trace_seccomp)

#define MOST 512u
struct insn { uint16_t code; uint8_t jt, jf; uint32_t k; };

static uint32_t step_through(const struct insn *p, size_t n, const uint32_t *data)
{
    uint32_t a = 0, x = 0, m[16] = { 0 }, set = 0;
    for (size_t at = 0;; at++) {
        FUZZ_ASSERT(at < n);
        const struct insn i = p[at];
        uint32_t v = (i.code & 8) ? x : i.k;
        switch (i.code) {
        case 0x00: a = i.k; continue;
        case 0x01: x = i.k; continue;
        case 0x02: case 0x03:
            FUZZ_ASSERT(i.k < 16);
            m[i.k] = i.code == 2 ? a : x;
            set |= 1u << i.k;
            continue;
        case 0x05: at += i.k; continue;
        case 0x06: return i.k;
        case 0x16: return a;
        case 0x07: x = a; continue;
        case 0x87: a = x; continue;
        case 0x20:
            FUZZ_ASSERT(i.k % 4 == 0 && i.k < 64);
            a = data[i.k / 4];
            continue;
        case 0x60: case 0x61:
            FUZZ_ASSERT(i.k < 16 && (set & 1u << i.k));
            *(i.code == 0x60 ? &a : &x) = m[i.k];
            continue;
        case 0x80: a = 64; continue;
        case 0x81: x = 64; continue;
        case 0x84: a = 0u - a; continue;
        case 0x04: case 0x0c: a += v; continue;
        case 0x14: case 0x1c: a -= v; continue;
        case 0x24: case 0x2c: a *= v; continue;
        case 0x34:
            FUZZ_ASSERT(v != 0);
            a /= v;
            continue;
        case 0x3c:
            if (v == 0)
                return 0;   /* a divisor of X's that is zero ends the program with 0 */
            a /= v;
            continue;
        case 0x44: case 0x4c: a |= v; continue;
        case 0x54: case 0x5c: a &= v; continue;
        case 0x64: case 0x74:
            FUZZ_ASSERT(v < 32);
            a = i.code == 0x64 ? a << v : a >> v;
            continue;
        case 0x6c: a <<= v & 31; continue;
        case 0x7c: a >>= v & 31; continue;
        case 0xa4: case 0xac: a ^= v; continue;
        case 0x15: case 0x1d: at += a == v ? i.jt : i.jf; continue;
        case 0x25: case 0x2d: at += a > v ? i.jt : i.jf; continue;
        case 0x35: case 0x3d: at += a >= v ? i.jt : i.jf; continue;
        case 0x45: case 0x4d: at += (a & v) != 0 ? i.jt : i.jf; continue;
        default: FUZZ_ASSERT(!"an operation that is none");
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint32_t call[16], answer = 0xdeadbeef;
    if (size < sizeof(call))
        return 0;
    memcpy(call, data, sizeof(call));
    size_t n = (size - sizeof(call)) / 8;
    if (n > MOST)
        n = MOST;
    /* Blocks of their own size, so that a step outside one is seen. */
    uint64_t *code = malloc(n * 8 + 1);
    uint16_t *ways = malloc(n * 2 + 1);
    FUZZ_ASSERT(code != NULL && ways != NULL);
    memcpy(code, data + sizeof(call), n * 8);
    if (seccomp_try(code, n, ways, call, &answer)) {
        struct insn *p = malloc(n * sizeof(*p));
        FUZZ_ASSERT(p != NULL);
        memcpy(p, code, n * sizeof(*p));
        FUZZ_ASSERT(p[n - 1].code == 0x06 || p[n - 1].code == 0x16);
        FUZZ_ASSERT(step_through(p, n, call) == answer);
        free(p);
    } else {
        FUZZ_ASSERT(answer == 0xdeadbeef);
    }
    free(ways);
    free(code);
    return 0;
}

/* Programs of every accepted operation, jumps kept near, so that mutation starts from ones that are taken. */
size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    static const uint16_t ops[] = { 0x00, 0x01, 0x02, 0x03, 0x05, 0x07, 0x87, 0x20, 0x60, 0x61, 0x80, 0x81, 0x84,
                                    0x04, 0x0c, 0x14, 0x1c, 0x24, 0x2c, 0x34, 0x3c, 0x44, 0x4c, 0x54, 0x5c, 0x64,
                                    0x6c, 0x74, 0x7c, 0xa4, 0xac, 0x15, 0x1d, 0x25, 0x2d, 0x35, 0x3d, 0x45, 0x4d };
    static const uint8_t step[8] = { 1, 2, 4, 5, 7, 8, 10, 11 };   /* none shares a factor with the 39 */
    const size_t count = sizeof(ops) / sizeof(ops[0]), n = 4 + count;
    if (i >= 8 || cap < 64 + n * 8)
        return 0;
    for (size_t b = 0; b < 64; b++)
        buf[b] = (uint8_t)(b * 37 + i);
    struct insn p[4 + sizeof(ops) / sizeof(ops[0])];
    p[0] = (struct insn){ 0x20, 0, 0, i * 4 };
    p[1] = (struct insn){ 0x02, 0, 0, 3 };
    for (size_t at = 0; at < count; at++) {
        uint16_t code = ops[(at * step[i] + i) % count];
        bool jump = (code & 7) == 5;
        p[2 + at] = (struct insn){ code, jump && code != 5, 0, code == 0x20 ? (uint32_t)(at % 16) * 4 : code == 5 ? 1 : 3 };
    }
    p[2 + count] = (struct insn){ 0x16, 0, 0, 0 };
    p[3 + count] = (struct insn){ 0x16, 0, 0, 0 };
    memcpy(buf + 64, p, sizeof(p));
    return 64 + sizeof(p);
}
