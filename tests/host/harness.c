/*
 * harness.c - Host implementations of the kernel services the memory
 * algorithms depend on: panic (as longjmp), logging (to stdout), and a
 * page-frame arena managed by the real buddy allocator.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <kernel/log.h>
#include <kernel/page.h>
#include <kernel/panic.h>
#include <kernel/pmm.h>
#include <kernel/printf.h>

#include "buddy.h"
#include "harness.h"

/* Named only: <kernel/net/netinfo.h> brings in the kernel's signal numbers, which are not those of every host's
 * <stdlib.h> (macOS's SIGBUS is 10, the kernel's 7: a macro redefined, and no host test built there). */
struct in6_addr;
struct netaddr;
struct net_via;

int harness_failures;
jmp_buf harness_panic_jmp;
bool harness_expect_panic;
char harness_last_panic[256];

/* --- kernel services --- */

void panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(harness_last_panic, sizeof(harness_last_panic), fmt, ap);
    va_end(ap);

    if (harness_expect_panic) {
        harness_release_all_locks();
        longjmp(harness_panic_jmp, 1);
    }

    fprintf(stderr, "\nunexpected KERNEL PANIC: %s\n", harness_last_panic);
    abort();
}

void panic_frame(const struct arch_trap_frame *frame, const char *fmt, ...)
{
    (void)frame;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(harness_last_panic, sizeof(harness_last_panic), fmt, ap);
    va_end(ap);
    if (harness_expect_panic) {
        harness_release_all_locks();
        longjmp(harness_panic_jmp, 1);
    }
    fprintf(stderr, "\nunexpected KERNEL PANIC: %s\n", harness_last_panic);
    abort();
}

void backtrace_print(const struct arch_trap_frame *from)
{
    (void)from;
}

/* The fuzz driver raises this to KLOG_ERROR + 1: a rejected input's
 * warnings are the expected outcome twenty thousand times over. */
int harness_klog_min = KLOG_WARN;

void (*harness_klog_hook)(int level, const char *line);

void klog(enum klog_level level, const char *fmt, ...)
{
    if (harness_klog_hook != NULL) {
        char line[512];
        va_list hp;
        va_start(hp, fmt);
        vsnprintf(line, sizeof(line), fmt, hp);
        va_end(hp);
        harness_klog_hook((int)level, line);
    }
    if ((int)level < harness_klog_min)
        return;
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

void kprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

/* Weak: a test that links the kernel's own formatter (kernel/core/printf.c) uses its. */
__attribute__((weak)) int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

/* --- page-frame arena --- */

struct page *pmm_page_array;
pfn_t pmm_max_pfn;
vaddr_t pmm_hhdm_base;
paddr_t pmm_hhdm_limit;

static void *g_arena;
static size_t g_arena_bytes;
static struct pmm_zone g_zone;

void host_arena_init(size_t bytes)
{
    bytes = (bytes + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    g_arena = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_arena == MAP_FAILED) {
        perror("mmap");
        exit(2);
    }
    g_arena_bytes = bytes;

    pmm_max_pfn = bytes / PAGE_SIZE;
    pmm_page_array = calloc(pmm_max_pfn, sizeof(struct page));
    for (pfn_t p = 0; p < pmm_max_pfn; p++) {
        pmm_page_array[p].flags = PG_RESERVED;
        pmm_page_array[p].zone = PMM_ZONE_NORMAL;
    }

    /* Physical address 0 is the arena start; the "direct map" is the
     * identity, so phys_to_virt(pa) == arena + pa. */
    pmm_hhdm_base = (vaddr_t)g_arena;
    pmm_hhdm_limit = bytes;

    buddy_zone_init(&g_zone, "host", 0, pmm_max_pfn);
    arch_irq_state_t s = spin_lock_irqsave(&g_zone.lock);
    buddy_free_range(&g_zone, 0, pmm_max_pfn);
    spin_unlock_irqrestore(&g_zone.lock, s);
}

void host_arena_destroy(void)
{
    free(pmm_page_array);
    pmm_page_array = NULL;
    munmap(g_arena, g_arena_bytes);
    g_arena = NULL;
}

uint64_t host_arena_free_pages(void)
{
    return g_zone.nr_pages_free;
}

struct page *pmm_alloc_pages(unsigned order, unsigned flags)
{
    if (order >= PMM_MAX_ORDER)
        return NULL;
    arch_irq_state_t s = spin_lock_irqsave(&g_zone.lock);
    struct page *page = buddy_alloc_block(&g_zone, order);
    spin_unlock_irqrestore(&g_zone.lock, s);
    if (page && (flags & PMM_FLAGS_ZERO))
        memset(page_to_virt(page), 0, PAGE_SIZE << order);
    return page;
}

void pmm_free_pages(struct page *page, unsigned order)
{
    if (page->flags & (PG_BUDDY | PG_RESERVED))
        panic("host pmm: bad free of pfn %llu", (unsigned long long)page_to_pfn(page));
    if (page->flags & (PG_SLAB | PG_KMALLOC_LARGE | PG_PAGETABLE))
        panic("host pmm: pfn %llu still owned", (unsigned long long)page_to_pfn(page));
    if (page->refcount != 1 || page->order != order)
        panic("host pmm: pfn %llu refcount %u order %u freed as %u",
              (unsigned long long)page_to_pfn(page), page->refcount, page->order, order);
    page->refcount = 0;
    arch_irq_state_t s = spin_lock_irqsave(&g_zone.lock);
    buddy_free_block(&g_zone, page, order);
    spin_unlock_irqrestore(&g_zone.lock, s);
}

/* --- runner --- */

/* arch/cpu.h: the kernel's are assembly. */
uint64_t arch_index_nospec(uint64_t index, uint64_t count);
uint64_t arch_index_nospec(uint64_t index, uint64_t count)
{
    return index < count ? index : 0;
}

void harness_fail(const char *file, int line, const char *expr)
{
    harness_failures++;
    printf("  FAIL %s:%d: %s\n", file, line, expr);
}

int harness_run(const struct host_test *tests, size_t count)
{
    int total_failures = 0;
    for (size_t i = 0; i < count; i++) {
        harness_failures = 0;
        printf("%-28s ", tests[i].name);
        fflush(stdout);
        tests[i].fn();
        printf("%s\n", harness_failures ? "FAIL" : "ok");
        total_failures += harness_failures;
    }
    printf("%s: %s\n", count ? "host-test" : "host-test (no tests)", total_failures ? "FAIL" : "PASS");
    return total_failures ? 1 : 0;
}

/* What udp.c, raw.c and ipv4.c ask of files that not every test of theirs has: nothing known, nothing in the way. */
bool netif_known(uint32_t net, uint32_t index);
bool ipv4_goes_by(uint32_t net, uint32_t dst, uint32_t index);
bool ipv6_goes_by(uint32_t net, const struct in6_addr *dst, uint32_t index);
uint32_t ipv4_width(uint32_t net, uint32_t dst, bool learnt);
uint32_t ipv6_width(uint32_t net, const struct in6_addr *dst, bool learnt);
bool udp_has_socket(uint32_t net, const struct netaddr *local, const struct netaddr *remote);
int net_via_refused(uint32_t net, const struct net_via *via, const struct netaddr *to);
__attribute__((weak)) bool netif_known(uint32_t net, uint32_t index) { (void)net, (void)index; return true; }
__attribute__((weak)) bool ipv4_goes_by(uint32_t net, uint32_t dst, uint32_t index) { (void)net; (void)dst, (void)index; return true; }
__attribute__((weak)) bool ipv6_goes_by(uint32_t net, const struct in6_addr *dst, uint32_t index) { (void)net; (void)dst, (void)index; return true; }
__attribute__((weak)) uint32_t ipv4_width(uint32_t net, uint32_t dst, bool learnt) { (void)net; (void)dst, (void)learnt; return 1500; }
__attribute__((weak)) uint32_t ipv6_width(uint32_t net, const struct in6_addr *dst, bool learnt) { (void)net; (void)dst, (void)learnt; return 1500; }
__attribute__((weak)) bool udp_has_socket(uint32_t net, const struct netaddr *local, const struct netaddr *remote)
{
    (void)net;
    (void)local, (void)remote;
    return false;
}
__attribute__((weak)) int net_via_refused(uint32_t net, const struct net_via *via, const struct netaddr *to)
{
    (void)net;
    (void)via, (void)to;
    return 0;
}

/* netns.c's and netdev.c's: one network, the machine's, unless a test says another, and no interface of software. */
struct netif;
struct mbuf;
uint32_t harness_net;
uint32_t netns_here(void);
uint32_t netns_act(uint32_t net);
uint32_t netns_get(uint32_t net);
void netns_put(uint32_t net);
void netns_init(void);
void netdev_init(void);
void netdev_addressed(struct netif *nif);
void netdev_facts(const struct netif *nif, uint32_t *kind, uint32_t *peer, uint32_t *there, uint32_t *master);
void bridge_input(struct netif *nif, struct mbuf *m);
void bridge_leave(struct netif *nif);
int bridge_sent(struct netif *nif, struct mbuf *m);
int netport_init(void);
int32_t wlan_dev_init(void);
__attribute__((weak)) uint32_t netns_here(void) { return harness_net; }
__attribute__((weak)) uint32_t netns_act(uint32_t net)
{
    uint32_t was = harness_net;
    harness_net = net;
    return was;
}
__attribute__((weak)) uint32_t netns_get(uint32_t net) { return net; }
__attribute__((weak)) void netns_put(uint32_t net) { (void)net; }
__attribute__((weak)) void netns_init(void) {}
__attribute__((weak)) void netdev_init(void) {}
__attribute__((weak)) void netdev_addressed(struct netif *nif) { (void)nif; }
__attribute__((weak)) void netdev_facts(const struct netif *nif, uint32_t *kind, uint32_t *peer, uint32_t *there,
                                        uint32_t *master)
{
    (void)nif, (void)kind, (void)peer, (void)there, (void)master;
}
__attribute__((weak)) void bridge_input(struct netif *nif, struct mbuf *m) { (void)nif, (void)m; }
__attribute__((weak)) void bridge_leave(struct netif *nif) { (void)nif; }
__attribute__((weak)) int bridge_sent(struct netif *nif, struct mbuf *m) { (void)nif, (void)m; return -1; }
__attribute__((weak)) int netport_init(void) { return 0; }
/* Wi-Fi's node, which tap_dev_init makes with its own: a test of tap.cee without wlan.cee has none. */
__attribute__((weak)) int32_t wlan_dev_init(void) { return 0; }

/* rtnetlink.c's, for a test of what calls it and not of what it tells. */
void rtnetlink_changed(void);
void rtnetlink_init(void);
__attribute__((weak)) void rtnetlink_changed(void) {}
__attribute__((weak)) void rtnetlink_init(void) {}
