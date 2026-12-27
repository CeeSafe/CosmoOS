/*
 * test_devfilter.c - The device filters of control groups (kernel/process/devfilter.c, generated from CeeSafe) on the
 * host. First the programs that a container's starter writes. Then programs made at random, most of them nearly right,
 * against a reading of the same instructions kept plainly here: which are taken, and what each answers to every kind
 * of question. Then groups with programs put on, replaced and taken off at random, against a list for each.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/object.h>
#include <kernel/process.h>
#include <kernel/string.h>

int printf(const char *fmt, ...);
void *calloc(size_t n, size_t size);
void free(void *p);

int dev_program_make(const void *insns, uint32_t count, struct kobject **out);
bool dev_program_is(struct kobject *obj);
struct kobject *dev_program_find(uint32_t id);
int dev_filter_attach(uint32_t group, struct kobject *program, struct kobject *old, bool alone);
int dev_filter_detach(uint32_t group, struct kobject *program);
void dev_filter_forget(uint32_t group);
uint32_t dev_filter_list(uint32_t group, uint32_t *ids, uint32_t room);
bool dev_filter_allows(uint32_t kind, uint64_t number, uint32_t access);

static int g_live;
void *kmalloc(size_t size, unsigned flags)
{
    uint8_t *p = calloc(1, size);
    for (size_t i = 0; i < size && !(flags & KMEM_ZERO); i++)
        p[i] = 0xa5;
    g_live++;
    return p;
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}
void kobject_init(struct kobject *obj, const struct kobject_type *type) { obj->type = type, obj->refcount = 1; }
void kobject_get(struct kobject *obj) { obj->refcount++; }
void kobject_put(struct kobject *obj)
{
    EXPECT(obj->refcount > 0);
    EXPECT(harness_locks_held() == 0);
    if (--obj->refcount == 0)
        obj->type->release(obj);
}
static struct process g_me;
struct process *process_current(void) { return &g_me; }
/* A tree of 16 groups: 0 at the top, n below (n - 1) / 2. */
uint64_t cgroup_ask(uint32_t id, uint32_t what)
{
    EXPECT(what == 20 && id != 0 && id < 16);
    return (id - 1) / 2;
}

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint64_t next(void)
{
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return g_rng * 0x2545f4914f6cdd1dull;
}
static uint32_t pick(uint32_t n) { return (uint32_t)((next() >> 24) % n); }

struct insn {
    uint8_t code, regs;
    int16_t off;
    int32_t imm;
};
#define I(c, to, from, o, n) ((struct insn){ (c), (uint8_t)((to) | (from) << 4), (o), (n) })
#define END I(0x95, 0, 0, 0, 0)

/* ---- the same instructions read plainly ---- */

static bool taken(const struct insn *p, unsigned n)
{
    bool half[64] = { false };
    if (n == 0 || p[n - 1].code != 0x95)
        return false;
    for (unsigned i = 0; i < n; i++) {
        if (p[i].code != 0x18)
            continue;
        if (i + 2 >= n || p[i].regs > 9 || p[i].off || p[i + 1].code || p[i + 1].regs || p[i + 1].off)
            return false;
        half[++i] = true;
    }
    if (half[n - 1])
        return false;
    for (unsigned i = 0; i < n; i++) {
        unsigned to = p[i].regs & 15, from = p[i].regs >> 4, kind = p[i].code & 7, op = p[i].code >> 4;
        bool reg = p[i].code & 8;
        if (half[i] || p[i].code == 0x18)
            continue;
        if (to > 10 || from > 10)
            return false;
        switch (kind) {
        case 1:
            if (p[i].code != 0x61 && p[i].code != 0x69 && p[i].code != 0x71)
                return false;
            unsigned w = p[i].code == 0x61 ? 4 : p[i].code == 0x69 ? 2 : 1;
            if (p[i].imm || p[i].off < 0 || p[i].off + w > 12 || p[i].off % w || to == 10)
                return false;
            break;
        case 4: case 7:
            if (op > 12 || to == 10 || p[i].off || (reg ? p[i].imm != 0 : from != 0))
                return false;
            if (op == 8 && (reg || p[i].imm))
                return false;
            break;
        case 5: case 6:
            if (p[i].code == 0x95) {
                if (p[i].regs || p[i].off || p[i].imm)
                    return false;
                break;
            }
            if (op == 8 || op == 9 || op > 13 || (op == 0 && (p[i].code != 0x05 || p[i].regs || p[i].imm)))
                return false;
            if (reg ? p[i].imm != 0 : from != 0)
                return false;
            if (p[i].off < 0 || i + 1 + (unsigned)p[i].off >= n || half[i + 1 + p[i].off])
                return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

struct reg { uint64_t v; bool address; };

static bool says(const struct insn *p, const uint32_t q[3])
{
    struct reg r[11] = { [1] = { 0, true } };
    uint8_t text[12];
    memcpy(text, q, 12);
    for (unsigned i = 0;; i++) {
        struct insn x = p[i];
        struct reg *to = &r[x.regs & 15], b = r[x.regs >> 4];
        unsigned kind = x.code & 7, op = x.code >> 4;
        if (!(x.code & 8))
            b = (struct reg){ (uint64_t)(int64_t)x.imm, false };
        if (x.code == 0x95)
            return !r[0].address && (uint32_t)r[0].v != 0;
        if (x.code == 0x18) {
            *to = (struct reg){ (uint32_t)x.imm | (uint64_t)(uint32_t)p[++i].imm << 32, false };
        } else if (kind == 1) {
            if (!r[x.regs >> 4].address)
                return false;
            uint64_t v = 0;
            memcpy(&v, text + x.off, x.code == 0x61 ? 4 : x.code == 0x69 ? 2 : 1);
            *to = (struct reg){ v, false };
        } else if (kind >= 5 && kind <= 6) {
            if (op == 0) {
                i += (unsigned)x.off;
                continue;
            }
            if (to->address || b.address)
                return false;
            uint64_t u = to->v, w = b.v;
            int64_t s = (int64_t)u, t = (int64_t)w;
            if (kind == 6)
                u = (uint32_t)u, w = (uint32_t)w, s = (int32_t)u, t = (int32_t)w;
            bool yes = op == 1 ? u == w : op == 2 ? u > w : op == 3 ? u >= w : op == 4 ? (u & w) != 0 : op == 5 ? u != w :
                       op == 6 ? s > t : op == 7 ? s >= t : op == 10 ? u < w : op == 11 ? u <= w : op == 12 ? s < t : s <= t;
            if (yes)
                i += (unsigned)x.off;
        } else {
            if (x.code == 0xbf && b.address) {
                *to = b;
                continue;
            }
            if ((op != 11 && to->address) || b.address)
                return false;
            uint64_t u = to->address ? 0 : to->v, w = b.v, v;
            unsigned by = (unsigned)w & (kind == 4 ? 31 : 63);
            if (kind == 4)
                u = (uint32_t)u, w = (uint32_t)w;
            switch (op) {
            case 0: v = u + w; break;
            case 1: v = u - w; break;
            case 2: v = u * w; break;
            case 3: v = w ? u / w : 0; break;
            case 4: v = u | w; break;
            case 5: v = u & w; break;
            case 6: v = u << by; break;
            case 7: v = u >> by; break;
            case 8: v = -u; break;
            case 9: v = w ? u % w : u; break;
            case 10: v = u ^ w; break;
            case 11: v = w; break;
            default: v = kind == 4 ? (uint64_t)((int32_t)u >> by) : (uint64_t)((int64_t)u >> by); break;
            }
            *to = (struct reg){ kind == 4 ? (uint32_t)v : v, false };
        }
    }
}

/* ---- what is asked of the kernel's ---- */

/* `p` alone, in group 0, asked by a process of it. */
static bool ask(uint32_t kind, uint32_t major, uint32_t minor, uint32_t access)
{
    return dev_filter_allows(kind, (uint64_t)major << 32 | minor, access);
}

static struct kobject *made(const struct insn *p, unsigned n)
{
    struct kobject *o = NULL;
    int rc = dev_program_make(p, n, &o);
    EXPECT(rc == 0 || (rc == -EINVAL && o == NULL));
    return o;
}

/* As crun and runc write them: the question's fields in registers 2 to 5, a block for each rule from the last to the
 * first, and the default. */
static void known(void)
{
    static const struct insn p[] = {
        I(0x61, 2, 1, 0, 0), I(0x54, 2, 0, 0, 0xffff),    /* the kind */
        I(0x61, 3, 1, 0, 0), I(0x74, 3, 0, 0, 16),        /* the access */
        I(0x61, 4, 1, 4, 0), I(0x61, 5, 1, 8, 0),         /* the number */
        I(0x55, 2, 0, 4, 2), I(0x55, 4, 0, 3, 1), I(0x55, 5, 0, 2, 3), I(0xb7, 0, 0, 0, 1), END,       /* c 1:3 rwm */
        I(0x55, 2, 0, 3, 2), I(0x55, 4, 0, 2, 136), I(0xb7, 0, 0, 0, 1), END,                          /* c 136:* rwm */
        I(0x55, 2, 0, 5, 1), I(0xbc, 1, 3, 0, 0), I(0x54, 1, 0, 0, 1), I(0x5d, 1, 3, 2, 0),
        I(0xb7, 0, 0, 0, 1), END,                                                                      /* b *:* m */
        I(0xb7, 0, 0, 0, 0), END,
    };
    unsigned n = sizeof(p) / sizeof(p[0]);
    struct kobject *o = made(p, n);
    EXPECT(o != NULL && dev_program_is(o));
    EXPECT(ask(2, 9, 9, 6));                      /* no group has a program: everything */
    EXPECT(dev_filter_attach(0, o, NULL, false) == 0);
    EXPECT(ask(2, 1, 3, 7) && ask(2, 136, 5, 2) && ask(1, 8, 0, 1));
    EXPECT(!ask(2, 1, 5, 2) && !ask(1, 8, 0, 2) && !ask(1, 8, 0, 3) && !ask(1, 1, 3, 2) && !ask(2, 5, 1, 1));
    EXPECT(dev_filter_detach(0, o) == 0 && ask(2, 1, 5, 2));
    kobject_put(o);

    /* What must not be taken: a call, a jump back, out, or into a number's middle; the end missing or run past; the
     * stack's register written; reads outside the question; what newer programs mean by the unused parts. */
    static const struct { unsigned n; struct insn p[5]; } not[] = {
        { 1, { I(0xb7, 0, 0, 0, 1) } }, { 2, { I(0x85, 0, 0, 0, 1), END } }, { 2, { I(0x05, 0, 0, -1, 0), END } },
        { 2, { I(0x05, 0, 0, 1, 0), END } }, { 4, { I(0x05, 0, 0, 1, 0), I(0x18, 0, 0, 0, 1), I(0, 0, 0, 0, 0), END } },
        { 2, { I(0xb7, 10, 0, 0, 1), END } }, { 2, { I(0x61, 0, 1, 12, 0), END } }, { 2, { I(0x61, 0, 1, 2, 0), END } },
        { 2, { I(0x79, 0, 1, 0, 0), END } }, { 2, { I(0x63, 1, 0, 0, 0), END } }, { 2, { I(0x18, 0, 0, 0, 1), END } },
        { 2, { I(0xb7, 11, 0, 0, 1), END } }, { 2, { I(0xd4, 0, 0, 0, 32), END } }, { 2, { I(0x37, 0, 0, 1, 2), END } },
        { 2, { I(0xbf, 0, 1, 8, 0), END } }, { 2, { I(0x06, 0, 0, 0, 0), END } }, { 2, { I(0x18, 0, 1, 0, 1), END } },
        { 1, { I(0x9d, 0, 0, 0, 0) } }, { 0, { END } },
    };
    for (unsigned i = 0; i < sizeof(not) / sizeof(not[0]); i++) {
        o = NULL;
        EXPECT(dev_program_make(not[i].p, not[i].n, &o) == (not[i].n ? -EINVAL : -E2BIG) && o == NULL);
        EXPECT(!taken(not[i].p, not[i].n));
    }
    EXPECT(g_live == 0);
}

static uint32_t near(void)
{
    static const uint32_t v[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 16, 31, 32, 63, 136, 0xffff, 0x7fffffff, 0x80000000u, 0xffffffffu };
    return pick(4) ? v[pick(sizeof(v) / sizeof(v[0]))] : (uint32_t)next();
}

static struct insn random_insn(unsigned i, unsigned n)
{
    static const uint8_t reads[] = { 0x61, 0x69, 0x71 };
    static const uint8_t jumps[] = { 1, 2, 3, 4, 5, 6, 7, 10, 11, 12, 13 };
    unsigned to = pick(6), from = pick(6);
    uint8_t reg = pick(2) ? 8 : 0;
    switch (pick(8)) {
    case 0: case 1: {
        uint8_t c = reads[pick(3)];
        unsigned w = c == 0x61 ? 4 : c == 0x69 ? 2 : 1;
        return I(c, to, pick(4) ? 1 : from, (int16_t)(pick(12 / w) * w), 0);
    }
    case 2: case 3: case 4: {
        uint8_t op = (uint8_t)pick(13);
        if (op == 8)
            reg = 0;
        return I((uint8_t)(op << 4 | reg | (pick(2) ? 4 : 7)), to, reg ? from : 0, 0, reg || op == 8 ? 0 : (int32_t)near());
    }
    case 5: case 6:
        return I((uint8_t)(jumps[pick(11)] << 4 | reg | (pick(2) ? 5 : 6)), to, reg ? from : 0,
                 (int16_t)pick(n - i > 1 ? n - i - 1 : 1), reg ? 0 : (int32_t)near());
    default:
        return pick(3) ? END : I(0x05, 0, 0, (int16_t)pick(n - i > 1 ? n - i - 1 : 1), 0);
    }
}

static unsigned random_program(struct insn *p)
{
    unsigned n = 2 + pick(24);
    for (unsigned i = 0; i < n; i++) {
        if (pick(12) == 0 && i + 2 < n) {
            p[i] = I(0x18, pick(6), 0, 0, (int32_t)near());
            p[++i] = I(0, 0, 0, 0, (int32_t)near());
        } else {
            p[i] = random_insn(i, n);
        }
    }
    p[n - 1] = END;
    if (pick(4) == 0) {   /* one thing wrong, often */
        uint8_t *b = (uint8_t *)&p[pick(n)];
        b[pick(8)] ^= (uint8_t)(1u << pick(8));
    }
    return n;
}

static void random_programs(void)
{
    unsigned took = 0, yes = 0, no = 0;
    g_me.cgroup = 0;
    for (unsigned round = 0; round < 60000; round++) {
        struct insn p[32];
        unsigned n = random_program(p);
        struct kobject *o = made(p, n);
        EXPECT((o != NULL) == taken(p, n));
        if (o == NULL)
            continue;
        took++;
        EXPECT(dev_filter_attach(0, o, NULL, true) == 0);
        kobject_put(o);   /* the group's own reference holds it */
        for (unsigned k = 0; k < 8; k++) {
            uint32_t kind = 1 + pick(2), access = 1 + pick(7), major = near(), minor = near();
            bool want = says(p, (uint32_t[]){ access << 16 | kind, major, minor });
            EXPECT(ask(kind, major, minor, access) == want);
            want ? yes++ : no++;
        }
    }
    dev_filter_forget(0);
    printf("devfilter: %u of 60000 programs taken, %u yes, %u no\n", took, yes, no);
    EXPECT(took > 30000 && took < 59000 && yes > 10000 && no > 10000 && g_live == 0);
}

/* A program that says yes to all but what has minor `n`. */
static struct kobject *all_but(uint32_t n)
{
    struct insn p[] = { I(0x61, 2, 1, 8, 0), I(0xb7, 0, 0, 0, 1), I(0x55, 2, 0, 1, (int32_t)n), I(0xb7, 0, 0, 0, 0), END };
    return made(p, 5);
}

static void groups(void)
{
    enum { PROGRAMS = 12 };
    struct kobject *o[PROGRAMS];
    int have[16][9], count[16] = { 0 };
    unsigned full = 0;
    for (unsigned i = 0; i < PROGRAMS; i++)
        EXPECT((o[i] = all_but(i)) != NULL);
    for (unsigned round = 0; round < 40000; round++) {
        unsigned g = pick(16);
        int a = (int)pick(PROGRAMS), b = (int)pick(PROGRAMS), at = -1, other = -1;
        for (int i = 0; i < count[g]; i++) {
            at = have[g][i] == a ? i : at;
            other = have[g][i] == b ? i : other;
        }
        switch (pick(9)) {
        case 0: case 1: case 2: case 3: {
            int rc = dev_filter_attach(g, o[a], NULL, false);
            EXPECT(rc == (at >= 0 ? -EINVAL : count[g] == 8 ? -E2BIG : 0));
            full += rc == -E2BIG;
            if (rc == 0)
                have[g][count[g]++] = a;
            break;
        }
        case 4: {
            int rc = dev_filter_attach(g, o[a], o[b], false);
            EXPECT(rc == (at >= 0 ? -EINVAL : other < 0 ? -ENOENT : 0));
            if (rc == 0)
                have[g][other] = a;
            break;
        }
        case 5: {
            bool named = pick(4) != 0;
            int rc = dev_filter_detach(g, named ? o[a] : NULL);
            at = named ? at : count[g] ? 0 : -1;
            EXPECT(rc == (!named && count[g] > 1 ? -EINVAL : at < 0 ? -ENOENT : 0));
            if (rc == 0) {
                count[g]--;
                for (int i = at; i < count[g]; i++)
                    have[g][i] = have[g][i + 1];
            }
            break;
        }
        case 6:
            if (pick(6) == 0) {
                dev_filter_forget(g);
                count[g] = 0;
            } else if (pick(6) == 0) {
                EXPECT(dev_filter_attach(g, o[a], NULL, true) == (at >= 0 ? -EINVAL : 0));
                if (at < 0)
                    have[g][0] = a, count[g] = 1;
            }
            break;
        case 7: {
            uint32_t ids[9] = { 0 };
            EXPECT(dev_filter_list(g, ids, 4) == (uint32_t)count[g] && ids[4] == 0);
            for (int i = 0; i < count[g] && i < 4; i++) {
                struct kobject *f = dev_program_find(ids[i]);
                EXPECT(f == o[have[g][i]]);
                if (f != NULL)
                    kobject_put(f);
            }
            break;
        }
        default: {
            uint32_t minor = pick(PROGRAMS + 1);
            bool want = true;
            for (unsigned up = g;; up = (up - 1) / 2) {
                for (int i = 0; i < count[up]; i++)
                    want = want && have[up][i] != (int)minor;
                if (up == 0)
                    break;
            }
            g_me.cgroup = g;
            EXPECT(ask(1 + pick(2), pick(300), minor, 1 + pick(7)) == want);
        }
        }
        EXPECT(harness_locks_held() == 0);
    }
    EXPECT(full > 20);
    for (unsigned i = 0; i < PROGRAMS; i++) {
        uint32_t held = 1;
        for (unsigned g = 0; g < 16; g++)
            for (int k = 0; k < count[g]; k++)
                held += have[g][k] == (int)i;
        EXPECT(o[i]->refcount == held);
        kobject_put(o[i]);
    }
    for (unsigned g = 0; g < 16; g++)
        dev_filter_forget(g);
    EXPECT(g_live == 0 && dev_program_find(1) == NULL);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "devfilter: a container starter's program, and what is refused", known },
        { "devfilter: random programs against a plain reading", random_programs },
        { "devfilter: programs of groups against lists", groups },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
