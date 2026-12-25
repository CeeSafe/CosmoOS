/*
 * test_ip.c - The ip command (userland/system/ip.cee; docs/userland/design.md, "ip") run whole on the host, the control
 * device the test's: what it prints of each section, and the command each change writes. What it prints of IPv4 and of
 * link-local addresses is what the C it replaced printed, compared on 3 million random snapshots when it moved
 * (2026-12-23).
 */

#include "harness.h"

#include <cosmo/syscall.h>
#include <uapi/cosmo/netctl.h>

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cosmo_program_main(int argc, char **argv);

static char g_out[4096], g_err[1024];
static uint8_t g_snap[8192];
static size_t g_len;
static struct cosmo_netctl_ip6 g_cmd;
static unsigned g_writes;
static long g_refuse;
static unsigned g_cut;          /* a section whose count says more than there is */

long cosmo_open(const char *path, int flags, unsigned mode)
{
    (void)mode;
    EXPECT(strcmp(path, "/dev/net/tapctl") == 0 && (flags == COSMO_O_RDONLY || flags == COSMO_O_RDWR));
    return flags == COSMO_O_RDONLY ? 4 : 5;
}
long cosmo_read(int h, void *buf, size_t len)
{
    EXPECT(h == 4 && len >= COSMO_NETCTL_SNAPSHOT_MAX);
    memcpy(buf, g_snap, g_len);
    return (long)g_len;
}
long cosmo_write(int h, const void *buf, size_t len)
{
    if (h != 5) {
        strncat(h == 1 ? g_out : g_err, buf, len);
        return (long)len;
    }
    EXPECT(len == sizeof(g_cmd));
    memcpy(&g_cmd, buf, sizeof(g_cmd));
    g_writes++;
    return g_refuse != 0 ? g_refuse : (long)len;
}
long cosmo_close(int h) { (void)h; return 0; }

static void put(const void *p, size_t n)
{
    memcpy(g_snap + g_len, p, n);
    g_len += n;
}
static void section(unsigned which, const void *records, size_t size, unsigned n)
{
    struct cosmo_netctl_if_list h = { .version = COSMO_NETCTL_VERSION, .count = (uint16_t)(g_cut == which ? 1000 : n) };
    put(&h, sizeof(h));
    put(records, n * size);
}

static struct in6_addr six(const char *text)
{
    struct in6_addr a;
    EXPECT(inet_pton(AF_INET6, text, &a) == 1);
    return a;
}
#define SIX(field, text) do { struct in6_addr a_ = six(text); memcpy(field, &a_, 16); } while (0)

/* lo; eth0 with a lease and four IPv6 addresses beside its own; eth1 with nothing, down; a guest's tap. */
static void snapshot(void)
{
    static uint8_t junk[256];
    memset(junk, 0xa5, sizeof(junk));
    g_len = 0;
    struct cosmo_netctl_list l = { .version = COSMO_NETCTL_VERSION, .count = g_cut == 1 ? 9000 : 1 };
    put(&l, sizeof(l));
    put(junk, sizeof(struct cosmo_netctl_rule));
    struct cosmo_netctl_filter_list f = { .version = COSMO_NETCTL_VERSION, .rule_count = 2, .guest_count = g_cut == 2 ? 1000 : 1 };
    put(&f, sizeof(f));
    put(junk, sizeof(struct cosmo_netctl_filter_guest) + 2 * sizeof(struct cosmo_netctl_filter_rule));
    struct cosmo_netctl_flow_list w = { .version = COSMO_NETCTL_VERSION, .count = 1 };
    put(&w, sizeof(w));
    put(junk, sizeof(struct cosmo_netctl_flow));

    struct cosmo_netctl_lease lease = { .ifname = "eth0", .state = COSMO_NETCTL_DHCP_BOUND, .addr = inet_addr("10.0.2.15"),
                                        .mask = inet_addr("255.255.255.0"), .router = inet_addr("10.0.2.2"), .remaining_ms = 86399500 };
    section(3, &lease, sizeof(lease), 1);
    struct cosmo_netctl_if ifs[4] = {
        { .name = "lo", .index = 1, .flags = COSMO_NETCTL_IF_UP | COSMO_NETCTL_IF_LOOPBACK, .mtu = 65535, .addr = inet_addr("127.0.0.1"), .mask = inet_addr("255.0.0.0") },
        { .name = "tap0", .index = 2, .flags = COSMO_NETCTL_IF_UP | COSMO_NETCTL_IF_TAP, .mtu = 1500 },
        { .name = "eth0", .index = 3, .flags = COSMO_NETCTL_IF_UP, .mtu = 1500, .addr = lease.addr, .mask = lease.mask, .mac = { 0x52, 0x54, 0, 0xc0, 0x5f, 5 } },
        { .name = "eth1", .index = 4, .mtu = 9000 },
    };
    SIX(ifs[0].ip6_ll, "::1");
    SIX(ifs[2].ip6_ll, "fe80::5054:ff:fec0:5f05");
    section(4, ifs, sizeof(ifs[0]), 4);
    /* The lease's default route, and one by hand through the same router. */
    struct cosmo_netctl_route r[2] = { { .ifname = "eth0", .gateway = lease.router, .src = lease.addr, .flags = COSMO_NETCTL_RT_GATEWAY } };
    r[1] = r[0];
    r[1].dst = inet_addr("192.168.7.0");
    r[1].mask = inet_addr("255.255.255.0");
    section(5, r, sizeof(r[0]), 2);
    struct cosmo_netctl_neigh n = { .ifname = "eth0", .addr = lease.router, .mac = { 1, 2, 3, 4, 5, 6 }, .state = COSMO_NETCTL_NEIGH_REACHABLE };
    section(6, &n, sizeof(n), 1);
    struct cosmo_netctl_ip6_list h6 = { .version = COSMO_NETCTL_VERSION, .rule_count = 1, .flow_count = g_cut == 7 ? 1000 : 2 };
    put(&h6, sizeof(h6));
    put(junk, sizeof(struct cosmo_netctl_filter6) + 2 * sizeof(struct cosmo_netctl_flow6));

    struct cosmo_netctl_addr6 a[6] = {
        { .prefix = 64, .state = COSMO_NETCTL_ADDR6_VALID, .origin = COSMO_NETCTL_ORIGIN6_ROUTER, .valid_ms = 86400000, .preferred_ms = 14400999 },
        { .prefix = 64, .state = COSMO_NETCTL_ADDR6_VALID, .origin = COSMO_NETCTL_ORIGIN6_ROUTER, .valid_ms = 7200000, .preferred_ms = 0 },
        { .prefix = 48, .state = COSMO_NETCTL_ADDR6_VALID, .origin = COSMO_NETCTL_ORIGIN6_MANUAL, .valid_ms = ~0u, .preferred_ms = ~0u },
        { .prefix = 128, .state = COSMO_NETCTL_ADDR6_TENTATIVE, .origin = COSMO_NETCTL_ORIGIN6_MANUAL, .valid_ms = ~0u, .preferred_ms = ~0u },
        { .prefix = 64, .state = COSMO_NETCTL_ADDR6_DUPLICATE, .origin = COSMO_NETCTL_ORIGIN6_ROUTER, .valid_ms = 5000, .preferred_ms = 5000 },
        { .prefix = 64, .state = COSMO_NETCTL_ADDR6_TENTATIVE, .origin = COSMO_NETCTL_ORIGIN6_LINK, .valid_ms = ~0u, .preferred_ms = ~0u },
    };
    static const char *const texts[6] = { "2001:db8:1::5", "2001:db8:2::5", "2001:db8:a::5", "2001:db8:b::5", "2001:db8:c::5", "fe80::5054:ff:fec0:5f05" };
    struct cosmo_netctl_route6 r6[5] = {
        { .prefix = 0, .origin = COSMO_NETCTL_ORIGIN6_ROUTER, .expires_ms = 1799000 },
        { .prefix = 64, .origin = COSMO_NETCTL_ORIGIN6_ROUTER, .expires_ms = 86400000 },
        { .prefix = 48, .origin = COSMO_NETCTL_ORIGIN6_MANUAL, .expires_ms = ~0u },
        { .prefix = 32, .origin = COSMO_NETCTL_ORIGIN6_MANUAL, .expires_ms = ~0u },
        { .prefix = 128, .origin = COSMO_NETCTL_ORIGIN6_MANUAL, .expires_ms = ~0u },
    };
    static const char *const dst[5] = { "::", "2001:db8:1::", "2001:db8:a::", "2001:db9::", "2001:dba::1" };
    static const char *const via[5] = { "fe80::2", "::", "::", "2001:db8:a::1", "::" };
    for (unsigned i = 0; i < 6; i++) {
        strcpy(a[i].ifname, "eth0");
        SIX(a[i].addr, texts[i]);
    }
    for (unsigned i = 0; i < 5; i++) {
        strcpy(r6[i].ifname, "eth0");
        SIX(r6[i].dst, dst[i]);
        SIX(r6[i].gateway, via[i]);
    }
    struct cosmo_netctl_neigh6 n6[2] = { { .ifname = "eth0", .mac = { 0x52, 0x55, 10, 0, 2, 2 }, .state = COSMO_NETCTL_NEIGH_REACHABLE },
                                         { .ifname = "eth1", .state = COSMO_NETCTL_NEIGH_INCOMPLETE } };
    SIX(n6[0].addr, "fe80::2");
    SIX(n6[1].addr, "2001:db8:1::9");
    struct cosmo_netctl_net6_list net = { .version = COSMO_NETCTL_VERSION, .addr_count = g_cut == 8 ? 1000 : 6, .route_count = 5,
                                          .neigh_count = g_cut == 9 ? 1000 : 2 };
    put(&net, sizeof(net));
    put(a, sizeof(a));
    put(r6, sizeof(r6));
    put(n6, sizeof(n6));
}

static int ip(const char *args)
{
    static char words[256];
    char *argv[16] = { (char *)"ip" };
    int argc = 1;
    snprintf(words, sizeof(words), "%s", args);
    for (char *w = strtok(words, " "); w != NULL; w = strtok(NULL, " "))
        argv[argc++] = w;
    g_out[0] = g_err[0] = '\0';
    g_writes = 0;
    memset(&g_cmd, 0, sizeof(g_cmd));
    snapshot();
    return cosmo_program_main(argc, argv);
}

#define ETH0_6                                                                                       \
    "    inet6 2001:db8:1::5/64 scope global dynamic mngtmpaddr\n"                                   \
    "       valid_lft 86400sec preferred_lft 14400sec\n"                                             \
    "    inet6 2001:db8:2::5/64 scope global deprecated dynamic mngtmpaddr\n"                        \
    "       valid_lft 7200sec preferred_lft 0sec\n"                                                  \
    "    inet6 2001:db8:a::5/48 scope global\n"                                                      \
    "       valid_lft forever preferred_lft forever\n"                                               \
    "    inet6 2001:db8:b::5/128 scope global tentative\n"                                           \
    "       valid_lft forever preferred_lft forever\n"                                               \
    "    inet6 2001:db8:c::5/64 scope global dadfailed tentative dynamic mngtmpaddr\n"               \
    "       valid_lft 5sec preferred_lft 5sec\n"                                                     \
    "    inet6 fe80::5054:ff:fec0:5f05/64 scope link tentative\n"                                    \
    "       valid_lft forever preferred_lft forever\n"

static void test_shows(void)
{
    EXPECT(ip("a show dev eth0") == 0);
    EXPECT(strcmp(g_out, "3: eth0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 state UP\n"
                         "    link/ether 52:54:00:c0:5f:05 brd ff:ff:ff:ff:ff:ff\n"
                         "    inet 10.0.2.15/24 brd 10.0.2.255 scope global dynamic eth0\n"
                         "       valid_lft 86399sec preferred_lft 86399sec\n" ETH0_6) == 0);
    EXPECT(ip("-6 addr") == 0);
    EXPECT(strcmp(g_out, "1: lo: <LOOPBACK,UP,LOWER_UP> mtu 65535 state UNKNOWN\n"
                         "    inet6 ::1/128 scope host\n"
                         "       valid_lft forever preferred_lft forever\n"
                         "3: eth0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 state UP\n" ETH0_6) == 0);
    EXPECT(ip("-4 route") == 0);
    EXPECT(strcmp(g_out, "default via 10.0.2.2 dev eth0 proto dhcp src 10.0.2.15\n"
                         "192.168.7.0/24 via 10.0.2.2 dev eth0 proto static src 10.0.2.15\n") == 0);
    EXPECT(ip("-6 route") == 0);
    EXPECT(strcmp(g_out, "default via fe80::2 dev eth0 proto ra metric 1024 expires 1799sec pref medium\n"
                         "2001:db8:1::/64 dev eth0 proto kernel metric 256 expires 86400sec pref medium\n"
                         "2001:db8:a::/48 dev eth0 proto kernel metric 256 pref medium\n"
                         "2001:db9::/32 via 2001:db8:a::1 dev eth0 proto static metric 1024 pref medium\n"
                         "2001:dba::1 dev eth0 proto static metric 1024 pref medium\n"
                         "fe80::/64 dev eth0 proto kernel metric 256 pref medium\n") == 0);
    EXPECT(ip("-6 r s eth1") == 0 && g_out[0] == '\0');
    EXPECT(ip("n") == 0);
    EXPECT(strcmp(g_out, "10.0.2.2 dev eth0 lladdr 01:02:03:04:05:06 REACHABLE\n"
                         "fe80::2 dev eth0 lladdr 52:55:0a:00:02:02 REACHABLE\n"
                         "2001:db8:1::9 dev eth1 INCOMPLETE\n") == 0);
    EXPECT(ip("-4 neigh") == 0 && strchr(g_out, '\n') == g_out + strlen(g_out) - 1);
    EXPECT(ip("-6 neigh show dev eth1") == 0 && strcmp(g_out, "2001:db8:1::9 dev eth1 INCOMPLETE\n") == 0);
    EXPECT(ip("link show eth9") == 1 && strcmp(g_err, "ip: no such interface: eth9\n") == 0);
    for (g_cut = 1; g_cut <= 9; g_cut++)
        EXPECT(ip("a") == 1 && strcmp(g_err, "ip: the snapshot is shorter than its counts say\n") == 0 && g_out[0] == '\0');
    g_cut = 0;
}

static bool wrote(uint8_t what, unsigned on, const char *dev, const char *addr, unsigned prefix, const char *gateway)
{
    struct in6_addr a = six(addr), g = six(gateway);
    return g_writes == 1 && g_cmd.version == COSMO_NETCTL_VERSION && g_cmd.op == COSMO_NETCTL_IP6_SET && g_cmd.reserved == 0 &&
           g_cmd.what == what && g_cmd.on == on && strcmp(g_cmd.ifname, dev) == 0 && g_cmd.prefix == prefix &&
           memcmp(g_cmd.addr, &a, 16) == 0 && memcmp(g_cmd.gateway, &g, 16) == 0 && g_out[0] == '\0' && g_err[0] == '\0';
}

static void test_changes(void)
{
#define ADDR COSMO_NETCTL_IP6_ADDR
#define ROUTE COSMO_NETCTL_IP6_ROUTE
    EXPECT(ip("addr add 2001:db8::7/64 dev eth1") == 0 && wrote(ADDR, 1, "eth1", "2001:db8::7", 64, "::"));
    EXPECT(ip("-6 a add 2001:db8::7 dev eth1") == 0 && wrote(ADDR, 1, "eth1", "2001:db8::7", 128, "::"));
    EXPECT(ip("a del 2001:db8:a::5 dev eth0") == 0 && wrote(ADDR, 0, "eth0", "2001:db8:a::5", 48, "::"));
    EXPECT(ip("a del 2001:db8:a::5/64 dev eth0") == 0 && wrote(ADDR, 0, "eth0", "2001:db8:a::5", 64, "::"));
    EXPECT(ip("a auto off dev eth0") == 0 && wrote(COSMO_NETCTL_IP6_AUTO, 0, "eth0", "::", 0, "::"));
    EXPECT(ip("-6 a auto on dev eth0") == 0 && wrote(COSMO_NETCTL_IP6_AUTO, 1, "eth0", "::", 0, "::"));
    EXPECT(ip("route add 2001:dbb::/32 via 2001:db8:a::9 dev eth1") == 0 && wrote(ROUTE, 1, "eth1", "2001:dbb::", 32, "2001:db8:a::9"));
    /* The interface by the network the gateway is on; a link-local gateway has none. */
    EXPECT(ip("route add default via 2001:db8:a::9") == 0 && wrote(ROUTE, 1, "eth0", "::", 0, "2001:db8:a::9"));
    EXPECT(ip("route add default via fe80::1") == 2 && g_writes == 0 && strcmp(g_err, "ip: which interface? dev NAME: default\n") == 0);
    EXPECT(ip("-6 route add default dev eth0") == 0 && wrote(ROUTE, 1, "eth0", "::", 0, "::"));
    /* Taken away by what is said of it, the rest as it is; a router's own is not a hand's to find. */
    EXPECT(ip("route del 2001:db9::/32") == 0 && wrote(ROUTE, 0, "eth0", "2001:db9::", 32, "2001:db8:a::1"));
    EXPECT(ip("route del 2001:dba::1") == 0 && wrote(ROUTE, 0, "eth0", "2001:dba::1", 128, "::"));
    EXPECT(ip("route del 2001:db9::/32 via 2001:db8:a::2 dev eth0") == 0 && wrote(ROUTE, 0, "eth0", "2001:db9::", 32, "2001:db8:a::2"));
    EXPECT(ip("-6 route del default") == 2 && g_writes == 0);
    g_refuse = -COSMO_ENOENT;
    EXPECT(ip("a del 2001:db8::7/64 dev eth1") == 2 && strstr(g_err, "ip: 2001:db8::7/64: ") == g_err);
    g_refuse = 0;
}

static void test_refuses(void)
{
    static const char *const wrong[] = {
        "", "-5", "-6", "x", "links", "a show eth0 more", "a add", "a add 2001:db8::7/64", "a add 2001:db8::7/129 dev eth0",
        "a add 2001:db8::7/ dev eth0", "a add 2001:db8::7/1x dev eth0", "a add 2001:db8::7/0064 dev eth0", "a add 2001:db8::g dev eth0",
        "a add 2001:db8::7/64 dev", "a add 2001:db8::7/64 via ::1 dev eth0", "a add 2001:db8::7/64 dev a-name-longer-than-fifteen",
        "a set 2001:db8::7/64 dev eth0", "a auto maybe dev eth0", "a auto on", "r auto on dev eth0", "r add default", "r add 2001:db8::/32 via 10.0.0.1",
        "r add 2001:db8::/32 via 2001:db8::1/64 dev eth0", "r add 2001:db8::/32 metric 5", "a add 10.0.0.1/24 dev eth0",
        "-4 a add 2001:db8::7/64 dev eth0", "r add default via 10.0.2.2", "l set eth0 up", "n flush all",
        "a add 2001:0db8:0000:0000:0000:0000:0000:0000:0000:0000:0000:0000:0000:0000:0007/64 dev eth0",
    };
    for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++)
        EXPECT(ip(wrong[i]) == 2 && g_writes == 0 && g_err[0] != '\0' && g_out[0] == '\0');
}

static const struct host_test tests[] = {
    { "ip shows", test_shows },
    { "ip changes", test_changes },
    { "ip refuses", test_refuses },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
