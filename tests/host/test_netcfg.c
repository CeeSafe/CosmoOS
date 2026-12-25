/*
 * test_netcfg.c - The program that puts the DHCP leases into files
 * (userland/system/netcfg.cee; docs/userland/design.md, "netcfg") run whole
 * on the host, its system calls the test's: what `show` prints, both files
 * written once, the wait for a lease, a disk that is full, a snapshot that
 * lies about its counts, and `--watch`, which writes what a renewed lease
 * changed and leaves alone what it did not.
 */

#include "harness.h"

#include <cosmo/syscall.h>
#include <uapi/cosmo/netctl.h>

#include <arpa/inet.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cosmo_program_main(int argc, char **argv);

/* --- the files --- */
#define FILES 6
static struct {
    char name[64], data[800];
    size_t size;
    bool there;
} g_files[FILES];
static int g_open;             /* the file handle 3 is, or -1 */
static size_t g_at;
static bool g_full;            /* a write to a file stops halfway */
static unsigned g_writes;      /* files written whole and renamed */

static int file_at(const char *name)
{
    for (int i = 0; i < FILES; i++)
        if (g_files[i].there && strcmp(g_files[i].name, name) == 0)
            return i;
    return -1;
}

static void put_file(const char *name, const char *text)
{
    int i = file_at(name);
    for (int j = 0; i < 0 && j < FILES; j++)
        if (!g_files[j].there)
            i = j;
    EXPECT(i >= 0);
    g_files[i].there = true;
    snprintf(g_files[i].name, sizeof(g_files[i].name), "%s", name);
    g_files[i].size = strlen(text);
    memcpy(g_files[i].data, text, g_files[i].size);
}

static bool holds(const char *name, const char *text)
{
    int i = file_at(name);
    if (i < 0)
        return text == NULL;
    return text != NULL && g_files[i].size == strlen(text) && memcmp(g_files[i].data, text, g_files[i].size) == 0;
}

/* --- the snapshot --- */
static struct cosmo_netctl_lease g_lease[COSMO_NETCTL_MAX_LEASES];
static unsigned g_leases;
static unsigned char g_snap[4096];
static size_t g_snap_len;
static struct cosmo_netctl_dns6 g_dns6[COSMO_NETCTL_MAX_DNS6];
static unsigned g_servers6;
static int g_lie;              /* which count says more than there is */

static void *add(size_t n)
{
    void *p = g_snap + g_snap_len;
    memset(p, 0, n);
    g_snap_len += n;
    return p;
}

/* A section whose records no one here reads: `n` of `size` bytes. */
static void others(unsigned n, size_t size, unsigned lie)
{
    struct cosmo_netctl_if_list h = { .version = COSMO_NETCTL_VERSION, .count = (uint16_t)(g_lie == (int)lie ? 900 : n) };
    memcpy(add(sizeof(h)), &h, sizeof(h));
    memset(add(n * size), 0xa5, n * size);
}

/* A rule, a guest with two filter rules and three flows stand before the leases; the interfaces, routes, neighbours,
 * IPv6's rules, flows, addresses, routes and neighbours between them and the routers' name servers. */
static void snapshot(void)
{
    g_snap_len = 0;
    struct cosmo_netctl_list *l = add(sizeof(*l));
    *l = (struct cosmo_netctl_list){ .version = COSMO_NETCTL_VERSION, .count = g_lie == 1 ? 900 : 1 };
    if (g_lie == 9)
        l->version++;
    memset(add(sizeof(struct cosmo_netctl_rule)), 0xa5, sizeof(struct cosmo_netctl_rule));
    struct cosmo_netctl_filter_list *f = add(sizeof(*f));
    *f = (struct cosmo_netctl_filter_list){ .version = COSMO_NETCTL_VERSION, .rule_count = g_lie == 2 ? 900 : 2, .guest_count = 1 };
    size_t n = sizeof(struct cosmo_netctl_filter_guest) + 2 * sizeof(struct cosmo_netctl_filter_rule);
    memset(add(n), 0xa5, n);
    struct cosmo_netctl_flow_list w = { .version = COSMO_NETCTL_VERSION, .count = g_lie == 3 ? 900 : 3 };
    memcpy(add(sizeof(w)), &w, sizeof(w));   /* its place is not aligned for it */
    memset(add(3 * sizeof(struct cosmo_netctl_flow)), 0xa5, 3 * sizeof(struct cosmo_netctl_flow));
    struct cosmo_netctl_lease_list *h = add(sizeof(*h));
    h->version = COSMO_NETCTL_VERSION;
    h->count = (uint16_t)(g_lie == 4 ? 900 : g_leases);
    memcpy(add(g_leases * sizeof(g_lease[0])), g_lease, g_leases * sizeof(g_lease[0]));
    others(2, sizeof(struct cosmo_netctl_if), 5);
    others(1, sizeof(struct cosmo_netctl_route), 6);
    others(3, sizeof(struct cosmo_netctl_neigh), 7);
    struct cosmo_netctl_ip6_list six = { .version = COSMO_NETCTL_VERSION, .rule_count = g_lie == 10 ? 900 : 1, .flow_count = g_lie == 11 ? 900 : 2 };
    memcpy(add(sizeof(six)), &six, sizeof(six));
    n = sizeof(struct cosmo_netctl_filter6) + 2 * sizeof(struct cosmo_netctl_flow6);
    memset(add(n), 0xa5, n);
    struct cosmo_netctl_net6_list net = { .version = COSMO_NETCTL_VERSION, .addr_count = g_lie == 12 ? 900 : 3, .route_count = 1, .neigh_count = 2,
                                          .dns_count = (uint16_t)(g_lie == 13 ? g_servers6 + 1 : g_servers6) };
    memcpy(add(sizeof(net)), &net, sizeof(net));
    n = 3 * sizeof(struct cosmo_netctl_addr6) + sizeof(struct cosmo_netctl_route6) + 2 * sizeof(struct cosmo_netctl_neigh6);
    memset(add(n), 0xa5, n);
    memcpy(add(g_servers6 * sizeof(g_dns6[0])), g_dns6, g_servers6 * sizeof(g_dns6[0]));
}

static struct cosmo_netctl_lease *give(unsigned i, const char *ifname, uint8_t state, const char *dns0, const char *dns1,
                                       const char *hostname)
{
    struct cosmo_netctl_lease *l = &g_lease[i];
    memset(l, 0, sizeof(*l));
    memcpy(l->ifname, ifname, strlen(ifname));
    l->state = state;
    l->addr = inet_addr("10.0.2.15");
    l->mask = inet_addr("255.255.255.0");
    l->router = inet_addr("10.0.2.2");
    l->server = inet_addr("10.0.2.3");
    l->lease_s = 86400;
    l->t1_s = 43200;
    l->t2_s = 75600;
    l->remaining_ms = 86399500;
    l->dns_count = (uint8_t)((dns0 != NULL) + (dns1 != NULL));
    if (dns0 != NULL)
        l->dns[0] = inet_addr(dns0);
    if (dns1 != NULL)
        l->dns[1] = inet_addr(dns1);
    memcpy(l->hostname, hostname, strlen(hostname));
    if (i >= g_leases)
        g_leases = i + 1;
    return l;
}

/* --- the calls --- */
static char g_out[2048], g_err[2048];
static char g_uts[65];
static unsigned g_uts_set;
static jmp_buf g_end;
static void (*g_asleep)(unsigned n);   /* what happens while it sleeps, the n-th time */
static unsigned g_sleeps;
static uint64_t g_slept;

long cosmo_open(const char *path, int flags, unsigned mode)
{
    EXPECT(g_open < 0);
    if (strcmp(path, "/dev/net/tapctl") == 0) {
        if (g_lie == 8)
            return -COSMO_EPERM;
        snapshot();
        g_at = 0;
        return 4;
    }
    if (flags != COSMO_O_RDONLY) {
        EXPECT(flags == (COSMO_O_WRONLY | COSMO_O_CREAT | COSMO_O_TRUNC) && mode == 0644);
        put_file(path, "");
    }
    g_open = file_at(path);
    g_at = 0;
    return g_open < 0 ? -COSMO_ENOENT : 3;
}

long cosmo_read(int h, void *buf, size_t len)
{
    const void *from = h == 4 ? (void *)g_snap : g_files[g_open].data;
    size_t n = h == 4 ? g_snap_len : g_files[g_open].size;
    n = n < len ? n : len;
    memcpy(buf, from, n);
    return (long)n;
}

long cosmo_write(int h, const void *buf, size_t len)
{
    if (h == 1 || h == 2) {
        strncat(h == 1 ? g_out : g_err, buf, len);
        return (long)len;
    }
    EXPECT(h == 3 && g_open >= 0 && len < sizeof(g_files[0].data));
    len = g_full ? len / 2 : len;
    memcpy(g_files[g_open].data, buf, len);
    g_files[g_open].size = len;
    return (long)len;
}

long cosmo_close(int h)
{
    if (h == 3)
        g_open = -1;
    return 0;
}

long cosmo_unlink(const char *path)
{
    int i = file_at(path);
    if (i >= 0)
        g_files[i].there = false;
    return i >= 0 ? 0 : -COSMO_ENOENT;
}

long cosmo_rename(const char *from, const char *to)
{
    int f = file_at(from), t = file_at(to);
    EXPECT(f >= 0);
    if (t >= 0)
        g_files[t].there = false;
    snprintf(g_files[f].name, sizeof(g_files[f].name), "%s", to);
    g_writes++;
    return 0;
}

long cosmo_sethostname(const char *name, size_t len)
{
    EXPECT(len < sizeof(g_uts));
    memcpy(g_uts, name, len);
    g_uts[len] = '\0';
    g_uts_set++;
    return 0;
}

long cosmo_sleep_ns(uint64_t ns)
{
    g_slept += ns;
    if (g_asleep != NULL)
        g_asleep(++g_sleeps);
    return 0;
}

/* `netcfg ARGS`: its exit status, or -1 where the test ended it (longjmp from its sleep). */
static int netcfg(const char *args)
{
    static char words[256];
    char *argv[12] = { (char *)"netcfg" };
    int argc = 1;
    snprintf(words, sizeof(words), "%s", args);
    for (char *w = strtok(words, " "); w != NULL; w = strtok(NULL, " "))
        argv[argc++] = w;
    g_out[0] = g_err[0] = '\0';
    g_open = -1;
    g_sleeps = 0;
    g_slept = 0;
    g_writes = g_uts_set = 0;
    return setjmp(g_end) == 0 ? cosmo_program_main(argc, argv) : -1;
}

static void fresh(void)
{
    memset(g_files, 0, sizeof(g_files));
    memset(g_lease, 0, sizeof(g_lease));
    g_leases = 0;
    g_servers6 = 0;
    g_lie = 0;
    g_full = false;
    g_asleep = NULL;
    g_uts[0] = '\0';
}

#define HEAD "# written by netcfg from the DHCP lease\n"

static void test_show(void)
{
    fresh();
    EXPECT(netcfg("show") == 0 && strcmp(g_out, "netcfg: no DHCP clients (every interface is configured otherwise)\n") == 0);
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "10.0.2.3", "9.9.9.9", "box-1");
    give(1, "eth1", COSMO_NETCTL_DHCP_SELECTING, NULL, NULL, "");
    give(2, "ethlong8", COSMO_NETCTL_DHCP_REBINDING, NULL, NULL, "")->remaining_ms = 0xffffffffu;
    g_lease[3].state = 77;
    g_leases = 4;
    EXPECT(netcfg("show") == 0);
    EXPECT(strcmp(g_out,
                  "eth0: bound 10.0.2.15/24 gateway 10.0.2.2 server 10.0.2.3 lease 86400 s (T1 43200, T2 75600; 86399 s "
                  "left) dns 10.0.2.3 9.9.9.9 hostname box-1\n"
                  "eth1: selecting\n"
                  "ethlong8: rebinding 10.0.2.15/24 gateway 10.0.2.2 server 10.0.2.3 lease 86400 s (T1 43200, T2 75600; "
                  "4294967295 s left) dns none\n"
                  ": ?\n") == 0);
    EXPECT(g_writes == 0 && g_err[0] == '\0');
}

static void test_once(void)
{
    fresh();
    /* Two leases that name three servers between them, one twice; the first name is the machine's. */
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "10.0.2.3", "9.9.9.9", "");
    give(1, "eth1", COSMO_NETCTL_DHCP_RENEWING, "9.9.9.9", "10.1.1.1", "box-2");
    put_file("/etc/resolv.conf", "old\n");
    EXPECT(netcfg("") == 0 && g_slept == 0);
    EXPECT(holds("/etc/resolv.conf", HEAD "nameserver 10.0.2.3\nnameserver 9.9.9.9\nnameserver 10.1.1.1\n"));
    EXPECT(holds("/etc/hostname", "box-2\n") && strcmp(g_uts, "box-2") == 0);
    EXPECT(strstr(g_out, "netcfg: /etc/hostname: box-2 (from eth1's lease)\neth0: bound ") == g_out);
    EXPECT(strstr(g_out, "netcfg: /etc/resolv.conf: 3 nameserver(s)\n") != NULL && holds("/etc/resolv.conf.netcfg", NULL));
    /* A seed's name stands. */
    put_file("/var/lib/cloud/hostname", "mine\n");
    put_file("/etc/hostname", "mine\n");
    g_uts[0] = '\0';
    EXPECT(netcfg("--wait 0") == 0 && holds("/etc/hostname", "mine\n") && g_uts[0] == '\0');
    /* Other paths; a name of 63, the longest there is. */
    fresh();
    char name[64];
    memset(name, 'n', 63);
    name[63] = '\0';
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "1.2.3.4", NULL, name);
    EXPECT(netcfg("--resolv /tmp/r --hostname /tmp/h") == 0 && holds("/tmp/r", HEAD "nameserver 1.2.3.4\n"));
    int h = file_at("/tmp/h");
    EXPECT(h >= 0 && g_files[h].size == 64 && strcmp(g_uts, name) == 0);
}

/* What stops it: nothing named, a full disk, words it does not know, a snapshot that is not one. */
static void test_refused(void)
{
    fresh();
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, NULL, NULL, "");
    put_file("/etc/resolv.conf", "mine\n");
    EXPECT(netcfg("") == 1 && holds("/etc/resolv.conf", "mine\n") && g_writes == 0);
    EXPECT(strcmp(g_err, "netcfg: no lease and no router names a DNS server; left as it was: /etc/resolv.conf\n") == 0);
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "1.2.3.4", NULL, "");
    g_full = true;
    EXPECT(netcfg("") == 1 && holds("/etc/resolv.conf", "mine\n") && holds("/etc/resolv.conf.netcfg", NULL));
    EXPECT(strstr(g_err, "netcfg: writing /etc/resolv.conf: ") == g_err);
    g_full = false;
    static const char *const wrong[] = { "--wait", "--wait x", "--wait 601", "--wait 1x", "--wait 6000", "--resolv", "shout" };
    for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++)
        EXPECT(netcfg(wrong[i]) == 2 && g_err[0] != '\0' && g_writes == 0);
    for (g_lie = 1; g_lie <= 13; g_lie += g_lie == 7 ? 3 : 1)
        EXPECT(netcfg("show") == 1 && strcmp(g_err, "netcfg: the snapshot is shorter than its counts say\n") == 0);
    g_lie = 8;
    EXPECT(netcfg("show") == 1 && strstr(g_err, "netcfg: cannot open /dev/net/tapctl: ") == g_err);
    g_lie = 9;
    EXPECT(netcfg("show") == 1 && strstr(g_err, "version") != NULL);
}

/* A router's servers (RFC 8106): after the leases', and alone when no lease names one. */
static void test_routers(void)
{
    fresh();
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "10.0.2.3", NULL, "");
    g_dns6[0] = (struct cosmo_netctl_dns6){ .ifname = "eth0", .addr = { 0x20, 1, 0xd, 0xb8, [15] = 0x53 }, .expires_ms = 9 };
    g_dns6[1] = (struct cosmo_netctl_dns6){ .ifname = "eth1", .addr = { 0xfe, 0x80, [15] = 1 }, .expires_ms = 9 };
    g_servers6 = 2;
    EXPECT(netcfg("") == 0 && strstr(g_out, "3 nameserver(s)") != NULL);
    EXPECT(holds("/etc/resolv.conf", HEAD "nameserver 10.0.2.3\nnameserver 2001:db8::53\nnameserver fe80::1%eth1\n"));
    EXPECT(netcfg("show") == 0 && strstr(g_out, "eth0: a router's dns 2001:db8::53\neth1: a router's dns fe80::1%eth1\n") != NULL);
    g_leases = 0;
    EXPECT(netcfg("") == 0 && g_slept == 0 && holds("/etc/resolv.conf", HEAD "nameserver 2001:db8::53\nnameserver fe80::1%eth1\n"));
    /* All there can be: twelve and four. */
    for (unsigned i = 0; i < 4; i++) {
        char a[3][24];
        for (unsigned k = 0; k < 3; k++)
            snprintf(a[k], sizeof(a[k]), "255.255.25%u.25%u", k, i);
        struct cosmo_netctl_lease *l = give(i, "eth0", COSMO_NETCTL_DHCP_BOUND, a[0], a[1], "");
        l->dns[2] = inet_addr(a[2]);
        l->dns_count = 3;
        g_dns6[i] = (struct cosmo_netctl_dns6){ .ifname = "longname", .expires_ms = 9 };
        memset(g_dns6[i].addr, 0xfe, 16);
        g_dns6[i].addr[1] = 0x80;
    }
    g_servers6 = 4;
    EXPECT(netcfg("") == 0 && strstr(g_out, "16 nameserver(s)") != NULL);
    int f = file_at("/etc/resolv.conf");
    EXPECT(f >= 0 && g_files[f].size > 560 && memcmp(g_files[f].data + g_files[f].size - 15, "fefe%longname\n", 14) != 0 &&
           memcmp(g_files[f].data + g_files[f].size - 14, "fefe%longname\n", 14) == 0);
}

static void bound_late(unsigned n)
{
    if (n == 7)
        give(1, "eth1", COSMO_NETCTL_DHCP_BOUND, "10.1.1.1", NULL, "");
}

static void test_wait(void)
{
    fresh();
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, NULL, NULL, "");
    give(1, "eth1", COSMO_NETCTL_DHCP_REQUESTING, NULL, NULL, "");
    g_asleep = bound_late;
    EXPECT(netcfg("--wait 3") == 0 && g_slept == 700000000 && holds("/etc/resolv.conf", HEAD "nameserver 10.1.1.1\n"));
    fresh();
    give(0, "eth0", COSMO_NETCTL_DHCP_SELECTING, NULL, NULL, "");
    EXPECT(netcfg("--wait 3") == 1 && g_slept == 3000000000ull && g_writes == 0);
}

/* The watch, look by look: each step says what the last look did and sets what the next one sees. */
static void watched(unsigned n)
{
    switch (n) {
    case 1:   /* no lease yet: nothing written */
        EXPECT(g_writes == 0 && g_slept == 30000000000ull);
        give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "10.0.2.3", NULL, "box-1");
        break;
    case 2:   /* the lease that came late */
        EXPECT(g_writes == 2 && holds("/etc/resolv.conf", HEAD "nameserver 10.0.2.3\n") && holds("/etc/hostname", "box-1\n"));
        put_file("/etc/resolv.conf", "by hand\n");
        g_lease[0].remaining_ms -= 30000;
        break;
    case 3:   /* renewed, the same: a hand's edit stands */
        EXPECT(g_writes == 2 && holds("/etc/resolv.conf", "by hand\n"));
        g_lease[0].dns[0] = inet_addr("10.0.2.53");
        g_full = true;
        break;
    case 4:   /* another server, and no room for the file: the next look tries again */
        EXPECT(g_writes == 2 && holds("/etc/resolv.conf", "by hand\n") && g_err[0] != '\0');
        g_full = false;
        break;
    case 5:
        EXPECT(g_writes == 3 && holds("/etc/resolv.conf", HEAD "nameserver 10.0.2.53\n") && g_uts_set == 1);
        g_lease[0].state = COSMO_NETCTL_DHCP_SELECTING;
        break;
    case 6:   /* the lease ended: what is there is left */
        EXPECT(g_writes == 3 && holds("/etc/resolv.conf", HEAD "nameserver 10.0.2.53\n"));
        give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "10.0.2.53", NULL, "box-9");
        break;
    default:
        EXPECT(g_writes == 4 && holds("/etc/hostname", "box-9\n") && strcmp(g_uts, "box-9") == 0);
        longjmp(g_end, 1);
    }
}

static void stop(unsigned n)
{
    (void)n;
    longjmp(g_end, 1);
}

static void test_watch(void)
{
    fresh();
    g_asleep = watched;
    EXPECT(netcfg("--watch") == -1 && g_sleeps == 7);
    /* A file that says it already is not written again; the interval given. */
    fresh();
    give(0, "eth0", COSMO_NETCTL_DHCP_BOUND, "10.0.2.3", NULL, "box-1");
    put_file("/etc/resolv.conf", HEAD "nameserver 10.0.2.3\n");
    put_file("/etc/hostname", "box-1\n");
    g_asleep = stop;
    EXPECT(netcfg("--watch 5 --resolv /etc/resolv.conf") == -1 && g_slept == 5000000000ull && g_writes == 0);
    EXPECT(netcfg("--watch 0") == 2);
}

static const struct host_test tests[] = {
    { "netcfg show", test_show },       { "netcfg once", test_once },
    { "netcfg routers", test_routers },   { "netcfg refused", test_refused },
    { "netcfg wait", test_wait },       { "netcfg watch", test_watch },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
