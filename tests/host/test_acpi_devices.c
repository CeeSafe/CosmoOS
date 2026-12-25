/*
 * test_acpi_devices.c - Host test of what the kernel makes of a machine's tables: the namespace, the bus "acpi", the
 * events and the clock (drivers/acpi/acpi_ns.cee, acpi_bus.cee, acpi_crs.cee, acpi_events.cee, acpi_clock.cee), over the
 * real interpreter and two made-up tables (tests/host/aml/board.asl, devices.asl).
 *
 * The device model, the interrupts, the threads and the hardware are the test's: an interrupt is a call of the handler
 * that the code gave, and the thread's loop runs until it would wait. ASan and UBSan.
 */

#include "harness.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kernel/acpi.h>
#include <kernel/acpi_crs_types.h>
#include <kernel/acpi_sleep_types.h>
#include <kernel/device.h>
#include <kernel/irq.h>
#include <kernel/kmalloc.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>

#include <drivers/pci.h>

#include "aml/board.h"
#include "aml/devices.h"

void acpi_gpe_came(uint32_t number);

/* --- memory --- */

void *kmalloc(size_t size, unsigned flags) { return flags & KMEM_ZERO ? calloc(1, size) : malloc(size); }
void kfree(void *p) { free(p); }

/* --- the device model: a list --- */

static struct bus_type *g_bus;
static struct device *g_devices[64];
static unsigned g_nr;

void bus_register(struct bus_type *bus) { g_bus = bus; }

/* A PCI function, for device_irq_request: with MSI-X, with a table that has no vector left, or with MSI alone. */
static struct bus_type g_pci_bus = { .name = "pci" };
static int g_msix, g_msix_vector, g_msi;
struct bus_type *bus_find(const char *name) { return strcmp(name, "pci") == 0 ? &g_pci_bus : NULL; }
int pci_msix_enable(struct pci_device *p, unsigned want)
{
    EXPECT(want == 1);
    p->msix.table = g_msix > 0 ? 0x1000 : 0;
    return g_msix;
}
int pci_msix_request(struct pci_device *p, unsigned index, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    EXPECT(p->msix.table != 0 && index == 0 && fn != NULL && arg == p && strcmp(name, "t") == 0 && cpu == IRQ_CPU_ANY);
    return g_msix_vector;
}
void pci_msix_disable(struct pci_device *p) { p->msix.table = 0; }
int pci_msi_enable(struct pci_device *p, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    EXPECT(p->msix.table == 0 && fn != NULL && arg == p && strcmp(name, "t") == 0 && cpu == IRQ_CPU_ANY);
    return p->msi_vector = g_msi;
}
void pci_msi_disable(struct pci_device *p) { p->msi_vector = -1; }

void device_setup(struct device *d, struct bus_type *bus, struct device *parent, const char *name)
{
    (void)parent;
    d->bus = bus;
    snprintf(d->name, sizeof(d->name), "%s", name);
}

int device_add_resource(struct device *d, enum resource_type type, uint64_t start, uint64_t size, unsigned flags)
{
    if (d->nr_res == DEVICE_MAX_RESOURCES)
        return -12;
    d->res[d->nr_res++] = (struct resource){ .type = type, .start = start, .size = size, .flags = flags };
    return 0;
}

const struct resource *device_resource(const struct device *d, enum resource_type type, unsigned index)
{
    for (unsigned i = 0; i < d->nr_res; i++)
        if (d->res[i].type == type && index-- == 0)
            return &d->res[i];
    return NULL;
}

int device_register(struct device *d)
{
    EXPECT(d->release != NULL && g_nr < 64);
    for (unsigned i = 0; i < g_nr; i++)
        EXPECT(strcmp(g_devices[i]->name, d->name) != 0);
    g_devices[g_nr++] = d;
    return 0;
}

void device_release_static(struct device *d) { (void)d; }

static struct device *find(const char *name)
{
    for (unsigned i = 0; i < g_nr; i++)
        if (strcmp(g_devices[i]->name, name) == 0)
            return g_devices[i];
    return NULL;
}

static bool takes(const char *device, const char *first, const char *second)
{
    const char *const ids[] = { first, second, NULL };
    struct device_driver drv = { .match_data = ids };
    struct device *d = find(device);
    EXPECT(d != NULL);
    return d != NULL && g_bus->match(d, &drv);
}

/* --- interrupts and hardware --- */

static struct { interrupt_handler_fn fn; void *arg; unsigned flags; bool on; } g_irq[64];

int irq_request(unsigned irq, interrupt_handler_fn fn, void *arg, const char *name, unsigned flags, unsigned cpu)
{
    (void)name;
    (void)cpu;
    EXPECT(irq < 64 && g_irq[irq].fn == NULL);
    g_irq[irq].fn = fn;
    g_irq[irq].arg = arg;
    g_irq[irq].flags = flags;
    return 0;
}

int irq_enable(unsigned irq) { g_irq[irq].on = true; return 0; }
int irq_disable(unsigned irq) { g_irq[irq].on = false; return 0; }
int irq_release(unsigned irq) { g_irq[irq].fn = NULL; g_irq[irq].on = false; return 0; }
int irq_vector_of(unsigned irq) { return 100 + (int)irq; }

unsigned irq_legacy_to_gsi(unsigned isa, unsigned *flags)
{
    (void)flags;
    return isa == 0 ? 2 : isa;
}

static bool interrupt(unsigned irq)
{
    if (g_irq[irq].fn == NULL || !g_irq[irq].on)
        return false;
    g_irq[irq].fn(0, NULL, g_irq[irq].arg);
    return true;
}

static uint32_t g_pl061[1024];     /* the controller's page */

vaddr_t vm_map_phys(paddr_t pa, size_t size, vm_prot_t prot, enum vm_cache cache)
{
    (void)prot;
    EXPECT(pa == 0x09030000 && size == 4096 && cache == VM_CACHE_UC);
    return (vaddr_t)g_pl061;
}

static bool g_gpe[32];
static unsigned g_gpe_cleared;

bool arch_acpi_gpe(uint32_t number, bool on, bool clear);
bool arch_acpi_gpe(uint32_t number, bool on, bool clear)
{
    if (number >= 32)
        return false;
    g_gpe[number] = on;
    g_gpe_cleared += clear;
    return true;
}

static uint32_t g_config[2] = { 0, 0xfebd5000 };   /* the SATA controller's command and its registers' address */

int aml_hw_read(uint32_t space, uint64_t a, uint32_t bits, uint64_t *v);
int aml_hw_write(uint32_t space, uint64_t a, uint32_t bits, uint64_t v);
int aml_hw_read(uint32_t space, uint64_t a, uint32_t bits, uint64_t *v)
{
    EXPECT(space == 2 && bits == 32 && (a >> 12) == (31 << 3 | 2));
    unsigned at = a & 0xfff;
    *v = at == 0 ? 0x29228086 : at == 4 ? g_config[0] : at == 8 ? 0x01060102 : at == 0x24 ? g_config[1] : 0;
    return 0;
}

int aml_hw_write(uint32_t space, uint64_t a, uint32_t bits, uint64_t v)
{
    EXPECT(space == 2 && bits == 32 && (a & 0xfff) == 4);
    g_config[0] = (uint32_t)v;
    return 0;
}

void aml_hw_sleep(uint64_t ms);
void aml_hw_stall(uint64_t us);
uint64_t aml_hw_time(void);
bool aml_hw_global_lock(bool take);
void aml_hw_sleep(uint64_t ms) { (void)ms; }
void aml_hw_stall(uint64_t us) { (void)us; }
uint64_t aml_hw_time(void) { static uint64_t t; return t += 10; }
bool aml_hw_global_lock(bool take) { (void)take; return true; }

/* --- the rest of the kernel --- */

static const unsigned char *g_tables[2];
static uint32_t g_lengths[2];
static struct acpi_soft_off g_soft;
static bool g_held, g_started, g_other_clock;
static unsigned g_signals, g_rtcdevs;
static void (*g_thread)(void *);
static jmp_buf g_waits;

const uint8_t *acpi_aml_table(size_t i, uint32_t *length)
{
    if (i > 1 || g_tables[i] == NULL)
        return NULL;
    *length = g_lengths[i];
    return g_tables[i];
}

const struct acpi_soft_off *acpi_soft_off_get(void) { return &g_soft; }
void acpi_soft_off_types(uint8_t a, uint8_t b) { (void)a; (void)b; }
bool arch_acpi_start(void);
bool arch_acpi_start(void) { return false; }
bool arch_irq_enabled(void);
bool arch_rtc_present(void) { return g_other_clock || acpi_clock_present(); }
void rtcdev_init(void) { g_rtcdevs++; }
int cmdline_get(const char *key, char *out, size_t len);
int cmdline_get(const char *key, char *out, size_t len) { (void)key; (void)out; (void)len; return -2; }

void mutex_init(struct mutex *m, const char *name) { (void)m; (void)name; }
void mutex_lock(struct mutex *m) { (void)m; EXPECT(!g_held); g_held = true; }
void mutex_unlock(struct mutex *m) { (void)m; EXPECT(g_held); g_held = false; }
bool mutex_trylock(struct mutex *m) { (void)m; bool was = g_held; g_held = true; return !was; }

void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq; (void)name; }
unsigned waitqueue_wake_one(struct waitqueue *wq) { (void)wq; return 0; }

void wait_floor_until(struct waitqueue *wq, bool (*cond)(void *), void *arg)
{
    (void)wq;
    EXPECT(!g_held);
    if (!cond(arg))
        longjmp(g_waits, 1);
}

struct thread *thread_create(void (*entry)(void *), void *arg, const char *name, int prio)
{
    (void)arg;
    (void)name;
    (void)prio;
    g_thread = entry;
    g_started = true;
    return NULL;
}

void thread_sleep_ns(uint64_t ns) { (void)ns; }
static uint64_t g_now;
uint64_t clock_now_ns(void) { return g_now; }
struct process *process_lookup(pid_t pid) { EXPECT(pid == 1); return (struct process *)&g_signals; }
void kobject_put(struct kobject *o) { (void)o; }

int signal_send(struct process *p, int sig, const struct signal_info *info)
{
    (void)p;
    (void)info;
    EXPECT(sig == SIGUSR2);
    g_signals++;
    return 0;
}

/* Day by day, so that it is nobody's formula. */
static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static unsigned month_days(int64_t y, unsigned m)
{
    static const unsigned char days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return days[m - 1] + (m == 2 && leap(y));
}

int64_t time_days_from_civil(int64_t y, unsigned m, unsigned d)
{
    int64_t days = d - 1;
    for (int64_t i = 1970; i < y; i++)
        days += 365 + leap(i);
    for (unsigned i = 1; i < m; i++)
        days += month_days(y, i);
    return days;
}

void time_civil_from_days(int64_t days, int64_t *y, unsigned *m, unsigned *d)
{
    for (*y = 1970; days >= 365 + leap(*y); (*y)++)
        days -= 365 + leap(*y);
    for (*m = 1; days >= month_days(*y, *m); (*m)++)
        days -= month_days(*y, *m);
    *d = (unsigned)days + 1;
}

/* The thread's work until it would wait. */
static void settle(void)
{
    EXPECT(g_thread != NULL);
    if (g_thread != NULL && setjmp(g_waits) == 0)
        g_thread(NULL);
}

/* --- the tables' own words --- */

uint32_t aml_find(uint32_t scope, const char *path);
uint32_t aml_evaluate(uint32_t n, const uint64_t *args, uint32_t nargs);
uint64_t aml_integer(uint32_t i);
void aml_drop(uint32_t i);

static uint64_t number(const char *path)
{
    uint32_t v = aml_evaluate(aml_find(0, path), NULL, 0);
    uint64_t n = aml_integer(v);
    aml_drop(v);
    return n;
}

/* Runs the thread and says which method ran, 0 for none; two at once are a failure. */
static uint64_t ran(void)
{
    static uint64_t before;
    settle();
    uint64_t now = number("\\RUNS"), what = now == before ? 0 : number("\\LAST");
    EXPECT(now - before <= 1);
    before = now;
    return what;
}

static void test_boot(void)
{
    g_tables[0] = aml_board;
    g_lengths[0] = sizeof(aml_board);
    g_tables[1] = aml_devices;
    g_lengths[1] = sizeof(aml_devices);
    acpi_ns_init();
    EXPECT(g_bus != NULL && strcmp(g_bus->name, "acpi") == 0);
    EXPECT(g_started && !g_held && g_signals == 0);
}

static void test_bus(void)
{
    /* PCI0, PWRB, LID0, GED0, GPO0, UAR0, UAR1, BUSX, SATY, CLSO, and devices.asl's HDAC and CLK0 */
    EXPECT(g_nr == 12);
    EXPECT(find("acpi:COSM0009:00") == NULL && find("acpi:COSM000A:00") == NULL);   /* absent, and in what is absent */

    struct device *u = find("acpi:PNP0501:00");
    EXPECT(u != NULL && find("acpi:PNP0501:01") != NULL);
    EXPECT(takes("acpi:PNP0501:00", "PNP0501", NULL) && takes("acpi:PNP0501:00", "NONE", "PNP0500"));
    EXPECT(takes("acpi:PNP0501:00", "COSM0501", NULL) && !takes("acpi:PNP0501:01", "PNP0500", "COSM0501"));
    EXPECT(!takes("acpi:PNP0501:00", "PNP050", "PNP05011") && !takes("acpi:PNP0501:00", "", NULL));
    EXPECT(u->nr_res == 3);
    EXPECT(u->res[0].type == RES_IO && u->res[0].start == 0x3f8 && u->res[0].size == 8);
    EXPECT(u->res[1].type == RES_IRQ && u->res[1].start == 4 && u->res[1].flags == 0);
    EXPECT(u->res[2].start == 9 && u->res[2].flags == (IRQ_TRIGGER_LEVEL | IRQ_POLARITY_LOW));

    struct device *c = find("acpi:C0C0330:00");
    EXPECT(c != NULL && takes("acpi:C0C0330:00", "C0C0330", NULL));
    EXPECT(c != NULL && c->nr_res == 4 && c->res[0].start == 0x880000000 && c->res[0].size == 0x10000);
    EXPECT(c != NULL && c->res[1].start == 0xfe000000 && c->res[1].size == 0x100);
    EXPECT(c != NULL && c->res[2].start == 50 && c->res[3].start == 51 && c->res[3].flags == IRQ_TRIGGER_LEVEL);

    /* SATA: the one that the caches do not see is left alone, the other is a driver's. */
    EXPECT(!takes("acpi:COSM000B:00", "C010601", "COSM000B"));
    EXPECT(takes("acpi:PRL4010:00", "C010601", NULL));
    struct device *s = find("acpi:PRL4010:00");
    const struct resource *r = s == NULL ? NULL : device_resource(s, RES_MMIO, 0);
    EXPECT(r != NULL && r->start == 0xfebd5000 && r->size == 0x1000 && g_config[0] == 6);

    /* Its interrupt, as a driver takes and gives it back. */
    EXPECT(s != NULL && device_irq_request(s, 1, (interrupt_handler_fn)abort, NULL, "none") == -19);
    EXPECT(s != NULL && device_irq_request(s, 0, (interrupt_handler_fn)abort, NULL, "sata") == 116);
    EXPECT(g_irq[16].on && g_irq[16].flags == IRQ_TRIGGER_LEVEL);
    device_irq_release(s, 0);
    device_irq_release(s, 1);
    EXPECT(g_irq[16].fn == NULL);
}

static void test_events(void)
{
    EXPECT(ran() == 0);

    /* General-purpose events: those with a method, but not the one that only wakes the machine. */
    for (unsigned i = 0; i < 32; i++)
        EXPECT(g_gpe[i] == (i == 2 || i == 31));
    unsigned cleared = g_gpe_cleared;
    g_gpe[2] = false;                       /* as the SCI's handler does */
    acpi_gpe_came(2);
    EXPECT(ran() == 0x102 && g_gpe[2] && g_gpe_cleared == cleared + 1);    /* a level's bit is cleared after */
    g_gpe[31] = false;
    acpi_gpe_came(31);
    acpi_gpe_came(7);
    acpi_gpe_came(33);
    EXPECT(ran() == 0x11f && g_gpe[31] && g_gpe_cleared == cleared + 1);   /* an edge's was already */
    EXPECT(ran() == 0);

    /* The generic event device: an edge, and a level that is held off until its method has run. */
    EXPECT(g_irq[41].flags == 0 && g_irq[42].flags == (IRQ_TRIGGER_LEVEL | IRQ_POLARITY_LOW));
    EXPECT(interrupt(41) && g_irq[41].on);
    EXPECT(ran() == 0x200 + 41 && g_signals == 0);
    EXPECT(interrupt(42) && !interrupt(42));
    EXPECT(ran() == 0x200 + 42 && g_irq[42].on);
    EXPECT(g_signals == 1);                 /* it said that the power button was pressed */

    /* Pins: 3 an edge that rises, 5 a level that is low. */
    EXPECT(g_pl061[0x410 / 4] == (1u << 3 | 1u << 5) && g_pl061[0x404 / 4] == 1u << 5);
    EXPECT((g_pl061[0x40c / 4] & 0x28) == 1u << 3 && g_pl061[0x408 / 4] == 0);
    g_pl061[0x418 / 4] = 1u << 3;
    EXPECT(interrupt(39) && g_pl061[0x410 / 4] == 1u << 5 && g_pl061[0x41c / 4] == 1u << 3);
    EXPECT(ran() == 0x303 && g_pl061[0x410 / 4] == (1u << 3 | 1u << 5) && g_signals == 2);
    g_pl061[0x418 / 4] = 1u << 5;
    EXPECT(interrupt(39));
    EXPECT(ran() == 0x305 && g_signals == 2);
    g_pl061[0x418 / 4] = 0;
    EXPECT(interrupt(39) && ran() == 0);

    /* A level that its method does not end: 200 runs in a second and no more, but any number over time. */
    for (unsigned i = 0; i < 1000; i++) {
        g_now += 10000000;
        acpi_gpe_came(2);
        EXPECT(ran() == 0x102);
    }
    g_now += 1000000000;
    for (unsigned i = 0; i < 200; i++) {
        g_gpe[2] = false;
        acpi_gpe_came(2);
        EXPECT(ran() == 0x102 && g_gpe[2]);
    }
    g_gpe[2] = false;
    acpi_gpe_came(2);
    EXPECT(ran() == 0 && !g_gpe[2]);
}

static void test_clock(void)
{
    EXPECT(acpi_clock_present() && g_rtcdevs == 1);
    uint64_t s = 0;
    EXPECT(acpi_clock_read(&s) && s == (uint64_t)time_days_from_civil(2031, 2, 3) * 86400 + 2 * 3600 + 5 * 60 + 6);
    static const uint64_t times[] = { 0, 951782400, 1735603200, 4102444799, 253402300799 };
    for (unsigned i = 0; i < 5; i++) {
        EXPECT(acpi_clock_write(times[i]) == 0);
        EXPECT(acpi_clock_read(&s) && s == times[i]);
    }
    EXPECT(acpi_clock_write(253402300800) == -22 && acpi_clock_write(~0ull) == -22 && !g_held);
}

/* Every cut and many changed bytes of a buffer that has all kinds: no read past its end (ASan), and it always ends. */
static void test_resources(void)
{
    static const uint8_t all[] = {
        0x22, 0x10, 0x00, 0x23, 0x00, 0x02, 0x18, 0x47, 1, 0xf8, 3, 0xf8, 3, 1, 8, 0x4b, 0x60, 0, 1,
        0x86, 9, 0, 1, 0, 0, 0xd5, 0xfe, 0, 0x10, 0, 0, 0x89, 10, 0, 1, 2, 40, 0, 0, 0, 41, 0, 0, 0,
        0x8c, 27, 0, 1, 0, 1, 0, 5, 0, 1, 0, 0, 0, 0, 23, 0, 0, 25, 0, 30, 0, 0, 0, 3, 0, 'G', 'P', 'O', '0', 0,
        0x79, 0,
    };
    struct acpi_resource r;
    size_t at = 0, which = 0;
    unsigned n = 0;
    while (acpi_crs_next(all, sizeof(all), &at, &which, &r))
        n++;
    EXPECT(n == 8);
    srand(7);
    for (unsigned round = 0; round < 200000; round++) {
        size_t length = (size_t)rand() % (sizeof(all) + 1);
        uint8_t *b = malloc(length + 1);
        memcpy(b + 1, all, length);         /* its end is the allocation's */
        for (unsigned k = 0; length != 0 && k < round % 4; k++)
            b[1 + (size_t)rand() % length] = (uint8_t)rand();
        at = which = 0;
        for (n = 0; acpi_crs_next(b + 1, length, &at, &which, &r); n++)
            if (n > 4096) {
                EXPECT(!"it ends");
                break;
            }
        free(b);
    }
}

/* The same two calls on a PCI function: one message, by MSI-X where it has a vector to give and by MSI where there is none. */
static void test_function(void)
{
    static struct pci_device p;
    p.dev.bus = &g_pci_bus;
    g_msix = 1, g_msix_vector = 70, g_msi = 71;
    EXPECT(device_irq_request(&p.dev, 0, (interrupt_handler_fn)abort, &p, "t") == 70 && p.msix.table != 0);
    device_irq_release(&p.dev, 0);
    EXPECT(p.msix.table == 0);
    g_msix_vector = -12;
    EXPECT(device_irq_request(&p.dev, 0, (interrupt_handler_fn)abort, &p, "t") == -12 && p.msix.table == 0);
    g_msix = -19;
    EXPECT(device_irq_request(&p.dev, 0, (interrupt_handler_fn)abort, &p, "t") == 71 && p.msi_vector == 71);
    device_irq_release(&p.dev, 0);
    EXPECT(p.msi_vector == -1);
    g_msi = -19;
    EXPECT(device_irq_request(&p.dev, 0, (interrupt_handler_fn)abort, &p, "t") == -19);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "boot", test_boot }, { "bus", test_bus }, { "events", test_events },
        { "clock", test_clock }, { "resources", test_resources }, { "function", test_function },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
