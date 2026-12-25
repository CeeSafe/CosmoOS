/*
 * test_vmnet.c - vmctl's network commands (userland/system/vmnet.cee: port-forward, filter, flows) on the host, the
 * control device the test's: the command each line writes, and what each listing prints, IPv4's as vmctl.c's C printed
 * it (compared on 3 million random command lines and 80,000 random snapshots when it moved, 2026-12-23) and IPv6's.
 */

#include "harness.h"

#include <cosmo/syscall.h>
#include <uapi/cosmo/netctl.h>

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int vmctl_net(int argc, char **argv);

static char g_out[4096], g_err[1024];
static uint8_t g_snap[8192], g_cmd[128];
static size_t g_snap_len, g_cmd_len;
static long g_refuse;     /* the write's error */
static unsigned g_opens, g_usage;

int vmctl_usage(void)
{
    g_usage++;
    return 2;
}

long cosmo_open(const char *path, int flags, unsigned mode)
{
    (void)mode;
    EXPECT(strcmp(path, "/dev/net/tapctl") == 0 && flags == COSMO_O_RDWR);
    g_opens++;
    return 7;
}

long cosmo_read(int h, void *buf, size_t len)
{
    EXPECT(h == 7 && len >= COSMO_NETCTL_SNAPSHOT_MAX);
    memcpy(buf, g_snap, g_snap_len);
    return (long)g_snap_len;
}

long cosmo_write(int h, const void *buf, size_t len)
{
    if (h == 1 || h == 2) {
        strncat(h == 1 ? g_out : g_err, buf, len);
        return (long)len;
    }
    EXPECT(h == 7 && len <= sizeof(g_cmd) && g_cmd_len == 0);
    memcpy(g_cmd, buf, len);
    g_cmd_len = len;
    return g_refuse != 0 ? g_refuse : (long)len;
}

long cosmo_close(int h)
{
    EXPECT(h == 7 && g_opens-- == 1);
    return 0;
}

/* `vmctl LINE`: its exit status. */
static int vmctl(const char *line)
{
    static char words[256];
    char *argv[16];
    int argc = 0;
    snprintf(words, sizeof(words), "%s", line);
    for (char *w = strtok(words, " "); w != NULL; w = strtok(NULL, " "))
        argv[argc++] = w;
    g_out[0] = g_err[0] = '\0';
    g_cmd_len = g_usage = 0;
    int rc = vmctl_net(argc, argv);
    EXPECT(g_opens == 0);
    return rc;
}

static void in6(uint8_t *to, const char *text) { EXPECT(inet_pton(AF_INET6, text, to) == 1); }

static bool wrote(const void *c, size_t n) { return g_cmd_len == n && memcmp(g_cmd, c, n) == 0; }

static void test_commands(void)
{
    struct cosmo_netctl f = { .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FORWARD_ADD, .proto = 6, .host_port = 8080,
                              .guest_port = 80, .guest_addr = inet_addr("10.0.3.15") };
    EXPECT(vmctl("port-forward add tcp 8080 10.0.3.15 80") == 0 && wrote(&f, sizeof(f)));
    f = (struct cosmo_netctl){ .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FORWARD_DEL, .proto = 17, .host_port = 53 };
    EXPECT(vmctl("port-forward del udp 53") == 0 && wrote(&f, sizeof(f)));
    EXPECT(vmctl("port-forward add tcp 0 10.0.3.15 80") == 1 && strcmp(g_err, "vmctl: bad port\n") == 0 && g_cmd_len == 0);
    EXPECT(vmctl("port-forward add tcp 1 10.0.3.x 80") == 1 && strcmp(g_err, "vmctl: bad guest address\n") == 0);
    g_refuse = -17;
    EXPECT(vmctl("port-forward add tcp 1 10.0.3.15 80") == 1 && strstr(g_err, "vmctl: port-forward add failed: ") == g_err);
    g_refuse = 0;

    struct cosmo_netctl_filter c = { .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER_ADD, .direction = 4, .proto = 6,
                                     .src_addr = inet_addr("192.168.0.0"), .src_prefix = 16, .dst_port = 22, .verdict = 1,
                                     .at_index = 2 };
    EXPECT(vmctl("filter add host world tcp 192.168.0.0/16 any 22 accept 2") == 0 && wrote(&c, sizeof(c)));
    c = (struct cosmo_netctl_filter){ .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER_DEL, .direction = 1, .proto = 1,
                                      .guest_addr = inet_addr("10.0.3.15"), .dst_port = 8, .dst_prefix = 32,
                                      .dst_addr = inet_addr("1.1.1.1") };
    EXPECT(vmctl("filter del 10.0.3.15 uplink icmp 1.1.1.1 echo-request drop") == 0 && wrote(&c, sizeof(c)));
    c = (struct cosmo_netctl_filter){ .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER_POLICY, .direction = 4 };
    EXPECT(vmctl("filter policy host world drop") == 0 && wrote(&c, sizeof(c)));

    /* An IPv6 address, on either side, or icmp6 makes the rule IPv6's; `any` beside one is any address. */
    struct cosmo_netctl_filter6 s = { .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER6_ADD, .direction = 4, .proto = 6,
                                      .src_prefix = 32, .dst_port = 22, .verdict = 1 };
    in6(s.src, "2001:db8::");
    EXPECT(vmctl("filter add host world tcp 2001:db8::/32 any 22 accept") == 0 && wrote(&s, sizeof(s)));
    s = (struct cosmo_netctl_filter6){ .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER6_DEL, .direction = 5, .proto = 17,
                                       .dst_prefix = 128, .dst_port = 53, .scope = 1 };
    in6(s.dst, "2001:db8:1234:5678:9abc:def0:1234:5678");
    EXPECT(vmctl("filter del host out udp any 2001:db8:1234:5678:9abc:def0:1234:5678 53 drop world") == 0 && wrote(&s, sizeof(s)));
    s = (struct cosmo_netctl_filter6){ .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER6_ADD, .direction = 4, .proto = 58,
                                       .dst_port = 128, .at_index = 65535 };
    EXPECT(vmctl("filter add host world icmp6 any any echo-request drop 65535") == 0 && wrote(&s, sizeof(s)));
    s.at_index = 0;
    s.proto = 0;
    s.dst_port = 0;
    EXPECT(vmctl("filter add host world any ::/0 any any drop") == 0 && wrote(&s, sizeof(s)));
    /* Said, and nothing written. */
    static const char *const mixed[] = { "filter add 10.0.3.15 host tcp 2001:db8::1 22 accept",
                                         "filter add 10.0.3.15 host icmp6 any any accept",
                                         "filter add host world tcp 2001:db8::1 1.2.3.4 22 accept",
                                         "filter add host world icmp ::1 any any accept",
                                         "filter add host world icmp6 1.2.3.4 any any accept",
                                         "filter add host world icmp6 any any 256 accept" };
    for (unsigned i = 0; i < sizeof(mixed) / sizeof(mixed[0]); i++)
        EXPECT(vmctl(mixed[i]) == 1 && g_err[0] != '\0' && g_cmd_len == 0 && g_usage == 0);
    static const char *const wrong[] = {
        "filter", "filter shout", "filter add host", "filter add host world tcp any 22 accept", "port-forward list 1",
        "filter add host world tcp 2001:db8::/129 any 22 accept", "filter add host world tcp 2001:db8::/ any 22 accept",
        "filter add host world tcp 1.2.3.4/33 any 22 accept", "filter add host world tcp 2001:db8::g any 22 accept",
        "filter add host world tcp any any 22 accept world", "filter add host out tcp any any 22 accept world guest",
        "filter add host out tcp any any 22 accept 0 5", "filter del host out tcp any any 22 accept 5",
        "filter policy host any drop", "filter policy ::1 world drop", "port-forward add icmp 1 10.0.3.15 1", "flows 1 2",
    };
    for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++)
        EXPECT(vmctl(wrong[i]) == 2 && g_usage == 1 && g_cmd_len == 0);
    EXPECT(vmctl("flows ::1") == 2 && strcmp(g_err, "vmctl: bad guest address\n") == 0);
    EXPECT(vmctl("probe") == -1);
}

static void *add(const void *from, size_t n)
{
    void *p = g_snap + g_snap_len;
    memcpy(p, from, n);
    g_snap_len += n;
    return p;
}

static size_t g_heads[8];   /* where the sections start */

static void snapshot(void)
{
    g_snap_len = 0;
    unsigned h = 0;
#define HEAD(type, ...) do { struct type v = { .version = COSMO_NETCTL_VERSION, __VA_ARGS__ }; g_heads[h++] = g_snap_len; \
                             add(&v, sizeof(v)); } while (0)
    uint32_t guest = inet_addr("10.0.3.15"), peer = inet_addr("93.184.216.34"), us = inet_addr("10.0.2.15");
    HEAD(cosmo_netctl_list, .count = 1);
    add(&(struct cosmo_netctl_rule){ .proto = 17, .host_port = 5353, .guest_port = 53, .guest_addr = guest }, 12);
    HEAD(cosmo_netctl_filter_list, .guest_count = 2, .rule_count = 4);
    add(&(struct cosmo_netctl_filter_guest){ .policy_output = 1 }, 12);
    add(&(struct cosmo_netctl_filter_guest){ .guest_addr = guest, .policy_to_uplink = 1 }, 12);
    add(&(struct cosmo_netctl_filter_rule){ .direction = 4, .proto = 6, .verdict = 1, .dst_port = 22, .index = 1 }, 24);
    add(&(struct cosmo_netctl_filter_rule){ .direction = 5, .proto = 1, .dst_port = 0xffff, .scope = 2, .index = 3,
                                            .dst_addr = peer, .dst_prefix = 24 }, 24);
    add(&(struct cosmo_netctl_filter_rule){ .guest_addr = guest, .direction = 3, .proto = 1, .dst_port = 3, .index = 0 }, 24);
    add(&(struct cosmo_netctl_filter_rule){ .guest_addr = guest, .direction = 9, .proto = 9, .dst_port = 9, .index = 1 }, 24);
    HEAD(cosmo_netctl_flow_list, .count = 3, .nat_quota = 32, .fw_quota = 33, .fw_host_quota = 64,
         .counters = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13ull << 40, 14 });
    add(&(struct cosmo_netctl_flow){ .table = 1, .kind = 1, .proto = 6, .flags = 1, .guest_addr = guest, .src_addr = guest,
                                     .dst_addr = peer, .src_port = 1024, .dst_port = 443, .nat_addr = us, .nat_port = 49152,
                                     .expires_ms = 1001 }, 32);
    add(&(struct cosmo_netctl_flow){ .table = 2, .kind = 4, .proto = 1, .src_addr = us, .dst_addr = peer, .src_port = 7,
                                     .expires_ms = 0xffffffff }, 32);
    add(&(struct cosmo_netctl_flow){ .table = 1, .kind = 2, .proto = 1, .guest_addr = guest, .src_addr = peer, .dst_addr = guest,
                                     .src_port = 9, .nat_addr = us, .nat_port = 10, .expires_ms = 1000 }, 32);
    HEAD(cosmo_netctl_lease_list, .count = 1);
    add(&(struct cosmo_netctl_lease){ .state = 4 }, sizeof(struct cosmo_netctl_lease));
    HEAD(cosmo_netctl_if_list, .count = 1);
    static const struct cosmo_netctl_if nif;
    add(&nif, sizeof(nif));
    HEAD(cosmo_netctl_route_list, .count = 1);
    add(&(struct cosmo_netctl_route){ .flags = 1 }, sizeof(struct cosmo_netctl_route));
    HEAD(cosmo_netctl_neigh_list, .count = 1);
    add(&(struct cosmo_netctl_neigh){ .state = 1 }, sizeof(struct cosmo_netctl_neigh));
    HEAD(cosmo_netctl_ip6_list, .rule_count = 3, .flow_count = 2);
    struct cosmo_netctl_filter6 r = { .version = COSMO_NETCTL_VERSION, .op = COSMO_NETCTL_FILTER6_ADD, .direction = 4, .proto = 6,
                                      .verdict = 0, .dst_port = 22, .at_index = 0, .src_prefix = 32, .dst_prefix = 128 };
    in6(r.src, "2001:db8::");
    in6(r.dst, "2001:db8:1234:5678:9abc:def0:1234:5678");
    add(&r, sizeof(r));
    add(&(struct cosmo_netctl_filter6){ .direction = 5, .proto = 58, .verdict = 1, .dst_port = 129, .at_index = 2, .scope = 1 }, sizeof(r));
    add(&(struct cosmo_netctl_filter6){ .direction = 4, .proto = 58, .verdict = 1, .dst_port = 0, .at_index = 4 }, sizeof(r));
    struct cosmo_netctl_flow6 w = { .proto = 17, .src_port = 5000, .dst_port = 53, .expires_ms = 29001 };
    in6(w.src, "2001:db8::15");
    in6(w.dst, "2620:fe::fe");
    add(&w, sizeof(w));
    w.proto = 58;
    w.src_port = 77;
    w.dst_port = 0;
    add(&w, sizeof(w));
#undef HEAD
}

static void test_lists(void)
{
    snapshot();
    EXPECT(vmctl("port-forward list") == 0 && strcmp(g_out, "udp 5353 -> 10.0.3.15:53\n") == 0);
    EXPECT(vmctl("filter list") == 0);
    EXPECT(strcmp(g_out, "host policy: world drop, out accept\n"
                         "10.0.3.15 policy: uplink accept, guest drop, host drop\n"
                         "host [0] world tcp from 2001:db8::/32 2001:db8:1234:5678:9abc:def0:1234:5678/128 22 drop\n"
                         "host [1] world tcp from any/0 any/0 22 accept\n"
                         "host [2] out icmp6 from ::/0 ::/0 echo-reply accept world\n"
                         "host [3] out icmp from any/0 93.184.216.34/24 any drop guest\n"
                         "host [4] world icmp6 from ::/0 ::/0 type0 accept\n"
                         "10.0.3.15 [0] host icmp any/0 type3 drop\n"
                         "10.0.3.15 [1] any any any/0 9 drop\n") == 0);
#define REFUSED "refused (machine-wide): masquerade 2 share, 3 table, 4 no port; port-forward 5 share, 6 table, 7 ambiguous; " \
                "guest-to-guest 10 share, 11 table\nhost flows not recorded: 14293651161088\n"
#define HOSTS "fw   host  icmp 10.0.2.15 id 7 -> 93.184.216.34 4294968s\n"
#define SIX "fw   host  udp  [2001:db8::15]:5000 -> [2620:fe::fe]:53 30s\n" \
            "fw   host  icmp6 2001:db8::15 id 77 -> 2620:fe::fe 30s\n"
    EXPECT(vmctl("flows") == 0);
    EXPECT(strcmp(g_out, "nat  10.0.3.15       2/32\nfw   host            3/64\n" REFUSED
                         "nat  masq  tcp  10.0.3.15:1024 -> 93.184.216.34:443 as 10.0.2.15:49152 est 2s\n" HOSTS
                         "nat  dnat  icmp 93.184.216.34 id 9 -> 10.0.3.15 via 10.0.2.15 id 10 1s\n" SIX) == 0);
    EXPECT(vmctl("flows host") == 0 && strcmp(g_out, "fw   host            3/64\n" REFUSED HOSTS SIX) == 0);
    EXPECT(vmctl("flows 10.0.4.15") == 0 && strcmp(g_out, REFUSED) == 0);

    /* Every count and version is checked before what it says is read. */
    size_t whole = g_snap_len;
    for (size_t n = 0; n < whole; n++) {
        g_snap_len = n;
        EXPECT(vmctl("flows") == 1 && g_out[0] == '\0' && strcmp(g_err, "vmctl: the snapshot is shorter than its counts say\n") == 0);
    }
    g_snap_len = whole;
    for (unsigned i = 0; i < 8; i++) {
        g_snap[g_heads[i]]++;
        EXPECT(vmctl("filter list") == 1 && g_out[0] == '\0' && g_err[0] != '\0');
        EXPECT(i != 0 || strcmp(g_err, "vmctl: snapshot version 11, this vmctl speaks 10\n") == 0);
        g_snap[g_heads[i]]--;
        g_snap[g_heads[i] + 3]++;
        EXPECT(vmctl("filter list") == 1 && g_out[0] == '\0');
        g_snap[g_heads[i] + 3]--;
    }
    g_snap[g_heads[1] + 5]++;
    EXPECT(vmctl("filter list") == 1);
    g_snap[g_heads[1] + 5]--;
    g_snap[g_heads[7] + 5]++;
    EXPECT(vmctl("filter list") == 1);
    g_snap[g_heads[7] + 5]--;
    EXPECT(vmctl("filter list") == 0);
}

static const struct host_test tests[] = {
    { "vmnet commands", test_commands },
    { "vmnet lists", test_lists },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
