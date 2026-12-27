/*
 * test_nft.c - The program that Netavark hands a container's published ports
 * to (userland/system/nft.cee; docs/userland/design.md, "nft") run whole on
 * the host, its system calls the test's: what it asks of /dev/net/tapctl,
 * the table it lists, a port that is taken, a machine that is full, the
 * rules it refuses, and documents cut short at every byte.
 */

#include "harness.h"

#include <cosmo/syscall.h>
#include <uapi/cosmo/netctl.h>

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cosmo_program_main(int argc, char **argv);

/* --- the files and the device --- */
#define ROOM 1048576   /* as the program has it */
static char g_state[ROOM], g_new[ROOM], g_out[ROOM], g_err[1024];
static size_t g_state_len, g_new_len, g_at, g_in_at;
static const char *g_in;
static bool g_there;                 /* the state is */
static unsigned g_stores, g_locks;
static struct cosmo_netctl g_forward[16];
static unsigned g_forwards, g_room, g_asked;
static const char *g_broken = "";    /* what does not open; "lock", "read" and "write": what fails */

long cosmo_open(const char *path, int flags, unsigned mode)
{
    (void)mode;
    if (strcmp(path, g_broken) == 0)
        return -COSMO_EACCES;
    if (strcmp(path, "/dev/net/tapctl") == 0)
        return flags == COSMO_O_RDONLY ? 8 : 4;
    if (strcmp(path, "/run/nft.lock") == 0)
        return 5;
    if (strcmp(path, "/run/nft.state") == 0) {
        EXPECT(flags == COSMO_O_RDONLY);
        g_at = 0;
        return g_there ? 6 : -COSMO_ENOENT;
    }
    EXPECT(strcmp(path, "/run/nft.state.new") == 0);
    g_new_len = 0;
    return 7;
}

/* What the device says of itself: a head, a record for each forward, and more that is not looked at. */
static long snapshot(void *buf, size_t len)
{
    if (strcmp(g_broken, "snapshot") == 0)
        return -COSMO_EIO;
    if (len < 65536)
        return -COSMO_EMSGSIZE;
    struct cosmo_netctl_list head = { COSMO_NETCTL_VERSION, (uint16_t)g_forwards };
    if (strcmp(g_broken, "version") == 0)
        head.version++;
    memcpy(buf, &head, sizeof(head));
    for (unsigned i = 0; i < g_forwards; i++) {
        const struct cosmo_netctl *f = &g_forward[i];
        struct cosmo_netctl_rule r = { f->proto, f->here, f->host_port, f->guest_port, 0, f->guest_addr };
        memcpy((char *)buf + sizeof(head) + i * sizeof(r), &r, sizeof(r));
    }
    size_t n = sizeof(head) + g_forwards * sizeof(struct cosmo_netctl_rule);
    if (strcmp(g_broken, "short") == 0)
        return (long)n - 1;
    memset((char *)buf + n, 0x5a, 40);
    return (long)n + 40;
}

long cosmo_read(int h, void *buf, size_t len)
{
    if (h == 8)
        return snapshot(buf, len);
    const char *from = h == 0 ? g_in + g_in_at : g_state + g_at;
    size_t left = h == 0 ? strlen(from) : g_state_len - g_at;
    size_t n = left < len ? left : len;
    if (h == 6 && strcmp(g_broken, "read") == 0)
        return -COSMO_EIO;
    n = n > 700 ? 700 : n;           /* a pipe gives what it has */
    memcpy(buf, from, n);
    *(h == 0 ? &g_in_at : &g_at) += n;
    return (long)n;
}

static long forward(const struct cosmo_netctl *c)
{
    unsigned i = 0;
    g_asked++;
    EXPECT(c->version == COSMO_NETCTL_VERSION && c->reserved2 == 0 && c->here <= 1);
    while (i < g_forwards && !(g_forward[i].proto == c->proto && g_forward[i].host_port == c->host_port))
        i++;
    if (c->op == COSMO_NETCTL_FORWARD_DEL) {
        if (i == g_forwards)
            return -COSMO_ENOENT;
        g_forward[i] = g_forward[--g_forwards];
        return sizeof(*c);
    }
    EXPECT(c->op == COSMO_NETCTL_FORWARD_ADD);
    if (i < g_forwards)
        return -COSMO_EEXIST;
    if (g_forwards == g_room)
        return -COSMO_ENOSPC;
    g_forward[g_forwards++] = *c;
    return sizeof(*c);
}

long cosmo_write(int h, const void *buf, size_t len)
{
    if (h == 4) {
        EXPECT(len == sizeof(struct cosmo_netctl));
        return forward(buf);
    }
    if (h == 7) {
        EXPECT(g_new_len + len <= ROOM);
        if (strcmp(g_broken, "write") == 0)
            return -COSMO_EIO;
        memcpy(g_new + g_new_len, buf, len);
        g_new_len += len;
        return (long)len;
    }
    EXPECT(h == 1 || h == 2);
    strncat(h == 1 ? g_out : g_err, buf, len);
    return (long)len;
}

long cosmo_close(int h)
{
    (void)h;
    return 0;
}

long cosmo_rename(const char *from, const char *to)
{
    EXPECT(strcmp(from, "/run/nft.state.new") == 0 && strcmp(to, "/run/nft.state") == 0);
    memcpy(g_state, g_new, g_new_len);
    g_state_len = g_new_len;
    g_there = true;
    g_stores++;
    return 0;
}

long cosmo_syscall6(long nr, long a1, long a2, long a3, long a4, long a5, long a6)
{
    EXPECT(nr == SYS_file_lock && a1 == 5 && a2 == (2 | 4)   /* exclusive, waited for */ && a3 == 0 && a4 == 0);
    (void)a5, (void)a6;
    g_locks++;
    return strcmp(g_broken, "lock") == 0 ? -COSMO_EINTR : 0;
}

/* --- running it --- */
static int run(const char *in, const char *const *words)
{
    char *argv[8];
    int argc = 0;
    while (words[argc] != NULL && argc < 7) {
        argv[argc] = (char *)words[argc];
        argc++;
    }
    argv[argc] = NULL;
    g_in = in;
    g_in_at = 0;
    memset(g_out, 0, sizeof(g_out));
    memset(g_err, 0, sizeof(g_err));
    return cosmo_program_main(argc, argv);
}

static int apply(const char *in)
{
    static const char *const words[] = { "nft", "-j", "-f", "-", NULL };
    return run(in, words);
}

static const char *list(const char *table)
{
    const char *const words[] = { "nft", "-j", "list", "table", "inet", table, NULL };
    EXPECT(run("", words) == 0);
    return g_out;
}

static unsigned count(const char *text, const char *what)
{
    unsigned n = 0;
    for (const char *p = text; (p = strstr(p, what)) != NULL; p++)
        n++;
    return n;
}

static bool forwards(unsigned proto, unsigned port, const char *guest, unsigned to, unsigned here)
{
    for (unsigned i = 0; i < g_forwards; i++)
        if (g_forward[i].proto == proto && g_forward[i].host_port == port && g_forward[i].guest_port == to &&
            g_forward[i].guest_addr == inet_addr(guest) && g_forward[i].here == here)
            return true;
    return false;
}

/* --- Netavark's words (1.14's, 2026-12-24, shortened) --- */
#define DOC(...) "{\"nftables\":[" __VA_ARGS__ "]}"
#define TABLE "{\"add\":{\"table\":{\"family\":\"inet\",\"name\":\"netavark\"}}}"
#define ADD_CHAIN(n) "{\"add\":{\"chain\":{\"family\":\"inet\",\"table\":\"netavark\",\"name\":\"" n "\"}}}"
#define RULE(verb, chain, expr) \
    "{\"" verb "\":{\"rule\":{\"family\":\"inet\",\"table\":\"netavark\",\"chain\":\"" chain "\",\"expr\":[" expr "]}}}"
#define DELETE_RULE(chain, handle) \
    "{\"delete\":{\"rule\":{\"family\":\"inet\",\"table\":\"netavark\",\"chain\":\"" chain "\",\"expr\":[],\"handle\":" handle "}}}"
#define OF_CHAIN(verb, chain) \
    "{\"" verb "\":{\"chain\":{\"family\":\"inet\",\"table\":\"netavark\",\"name\":\"" chain "\"}}}"
#define MATCH(field, of, right) \
    "{\"match\":{\"left\":{\"payload\":{\"protocol\":\"" of "\",\"field\":\"" field "\"}},\"right\":" right ",\"op\":\"==\"}}"
#define DNAT(addr, port) "{\"dnat\":{\"addr\":\"" addr "\",\"family\":\"ip\",\"port\":" port "}}"
#define JUMP(to) "{\"jump\":{\"target\":\"" to "\"}}"
#define D "nv_1_dnat"
#define SETUP TABLE "," ADD_CHAIN("POSTROUTING") "," ADD_CHAIN("NETAVARK-HOSTPORT-DNAT") "," ADD_CHAIN(D) "," \
    RULE("add", "POSTROUTING", "{\"masquerade\":null}")
#define PUBLISH(port, addr, to) \
    RULE("add", "NETAVARK-HOSTPORT-DNAT", MATCH("dport", "tcp", port) "," JUMP(D)) "," \
    RULE("add", D, MATCH("saddr", "ip", "\"127.0.0.1\"") "," MATCH("dport", "tcp", port) "," JUMP("X")) "," \
    RULE("add", D, MATCH("dport", "tcp", port) "," DNAT(addr, to))

static void fresh(void)
{
    g_there = false;
    g_state_len = 0;
    g_forwards = g_stores = g_asked = 0;
    g_room = 16;
}

static void test_published(void)
{
    fresh();
    EXPECT(strcmp(list("netavark"), "{\"nftables\":[{\"metainfo\":{\"version\":\"1.1.1\",\"release_name\":\"CosmoOS\",\"json_schema_version\":1}}]}\n") == 0);
    EXPECT(apply(DOC(SETUP)) == 0 && g_forwards == 0 && g_asked == 0 && g_locks == 1);
    EXPECT(apply(DOC(PUBLISH("8080", "10.88.0.2", "80"))) == 0);
    EXPECT(g_forwards == 1 && forwards(6, 8080, "10.88.0.2", 80, 0));
    EXPECT(apply(DOC(RULE("add", D, MATCH("daddr", "ip", "\"127.0.0.1\"") "," MATCH("dport", "udp", "8081") ","
                          DNAT("10.88.0.2", "53")))) == 0);
    EXPECT(g_forwards == 2 && forwards(17, 8081, "10.88.0.2", 53, 1));
    /* A chain that is there is not added twice, and what was asked before is not asked again. */
    EXPECT(apply(DOC(SETUP)) == 0 && g_asked == 2);
    list("netavark");
    EXPECT(count(g_out, "{\"chain\":{") == 3 && count(g_out, "{\"rule\":{") == 6 && count(g_out, "\"handle\":") == 10);
    EXPECT(count(g_out, "{\"table\":{") == 1 && count(g_out, "\n") == 1);
    EXPECT(strstr(g_out, "\"right\":8080,\"op\":\"==\"}},{\"dnat\":{\"addr\":\"10.88.0.2\",\"family\":\"ip\",\"port\":80}}],\"handle\":7}}") != NULL);
    list("other");
    EXPECT(count(g_out, "handle") == 0);

    /* Another container asks for the same port: nothing of its document counts. */
    char before[ROOM];
    size_t len = g_state_len;
    memcpy(before, g_state, len);
    EXPECT(apply(DOC(RULE("add", D, MATCH("dport", "tcp", "8090") "," DNAT("10.88.0.3", "90")) ","
                     PUBLISH("8080", "10.88.0.3", "80"))) == 1);
    EXPECT(strcmp(g_err, "nft: the port is published already\n") == 0);
    EXPECT(g_forwards == 2 && g_state_len == len && memcmp(before, g_state, len) == 0);

    /* The rules go by their handles, and the port with the one that published it. */
    EXPECT(apply(DOC(DELETE_RULE(D, "6"))) == 0 && g_forwards == 2);
    EXPECT(apply(DOC(DELETE_RULE(D, "7"))) == 0 && g_forwards == 1 && forwards(17, 8081, "10.88.0.2", 53, 1));
    EXPECT(apply(DOC(DELETE_RULE(D, "7"))) == 1 && strcmp(g_err, "nft: no such rule\n") == 0);
    EXPECT(apply(DOC(OF_CHAIN("delete", D))) == 1 && strstr(g_err, "has rules still") != NULL);
    EXPECT(apply(DOC(OF_CHAIN("flush", D) "," OF_CHAIN("delete", D))) == 0 && g_forwards == 0);
    EXPECT(apply(DOC(OF_CHAIN("delete", D))) == 1 && strstr(g_err, "no such chain") != NULL);
    EXPECT(apply(DOC("{\"delete\":{\"table\":{\"family\":\"inet\",\"name\":\"netavark\"}}}")) == 0 && g_state_len == 0);
}

#define HOSTPORTS "NETAVARK-HOSTPORT-DNAT"
#define HERE MATCH("daddr", "ip", "\"127.0.0.1\"")
#define LOCAL "{\"match\":{\"left\":{\"fib\":{\"result\":\"type\",\"flags\":[\"daddr\"]}},\"right\":\"local\",\"op\":\"==\"}}"

/* What a rule asks for on the way to the one that publishes counts for that one too. */
static void test_ways(void)
{
    static const struct {
        const char *ways;
        int here;
    } of[] = {
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "80") "," JUMP(D)), 1 },
        { RULE("add", HOSTPORTS, HERE "," JUMP(D)), 1 },
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "{\"range\":[79,80]}") "," JUMP(D)), 1 },
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "{\"range\":[80,81]}") "," JUMP(D)), 1 },
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "80") "," JUMP(D)) "," RULE("add", HOSTPORTS, MATCH("dport", "tcp", "80") "," JUMP(D)), 0 },
        { RULE("add", HOSTPORTS, MATCH("dport", "tcp", "80") "," JUMP(D)) "," RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "80") "," JUMP(D)), 0 },
        /* Those lead another port, another protocol and another chain. */
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "81") "," JUMP(D)), 0 },
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "79") "," JUMP(D)), 0 },
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "udp", "80") "," JUMP(D)), 0 },
        { RULE("add", HOSTPORTS, HERE "," MATCH("dport", "tcp", "80") "," JUMP("X")), 0 },
        /* The way to the way. */
        { RULE("add", "OUTPUT", HERE "," JUMP(HOSTPORTS)) "," RULE("add", HOSTPORTS, MATCH("dport", "tcp", "80") "," JUMP(D)), 1 },
        { RULE("add", "OUTPUT", HERE "," JUMP(HOSTPORTS)) "," RULE("add", "PREROUTING", LOCAL "," JUMP(HOSTPORTS)) ","
          RULE("add", HOSTPORTS, MATCH("dport", "tcp", "80") "," JUMP(D)), 0 },
        /* In a circle, which nft would not have: not for everybody. */
        { RULE("add", "X", JUMP(D)) "," RULE("add", D, JUMP("X")), 1 },
    };
    for (unsigned i = 0; i < sizeof(of) / sizeof(of[0]); i++) {
        char doc[4096];
        fresh();
        snprintf(doc, sizeof(doc), DOC("%s," RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("10.88.0.2", "8000"))), of[i].ways);
        EXPECT(apply(doc) == 0 && g_forwards == 1);
        if (!forwards(6, 80, "10.88.0.2", 8000, of[i].here))
            fprintf(stderr, "way %u leads for the others\n", i);
        EXPECT(forwards(6, 80, "10.88.0.2", 8000, of[i].here));
        EXPECT(count(list("netavark"), "\"dnat\"") == 1); /* and it is known again as the one in force */
    }
}

/* A container that went without a word: its network took the port along, and maybe somebody else has it since. */
static void test_gone(void)
{
    static const char one[] = DOC(PUBLISH("8080", "10.88.0.2", "80"));
    fresh();
    EXPECT(apply(DOC(SETUP)) == 0 && apply(one) == 0 && apply(DOC(PUBLISH("8082", "10.89.0.2", "82"))) == 0 && g_forwards == 2);
    EXPECT(count(list("netavark"), "\"dnat\"") == 2);
    g_forward[0] = g_forward[1], g_forwards = 1; /* the first one's */
    EXPECT(count(list("netavark"), "\"dnat\"") == 1 && strstr(g_out, "10.89.0.2") != NULL);
    EXPECT(apply(one) == 0 && g_forwards == 2 && forwards(6, 8080, "10.88.0.2", 80, 0)); /* the same again is in force again */
    EXPECT(count(list("netavark"), "\"dnat\"") == 2);
    unsigned i = g_forward[0].host_port == 8080 ? 0 : 1;
    g_forward[i].guest_addr = inet_addr("10.90.0.2");
    g_asked = 0;
    EXPECT(apply(DOC(OF_CHAIN("flush", D) "," OF_CHAIN("delete", D))) == 0); /* and it takes away only what is its own */
    EXPECT(g_asked == 1 && g_forwards == 1 && forwards(6, 8080, "10.90.0.2", 80, 0));
    EXPECT(apply(one) == 1 && strstr(g_err, "published already") != NULL);
}

static void test_ranges(void)
{
    fresh();
    EXPECT(apply(DOC(RULE("add", D, MATCH("dport", "udp", "{\"range\":[9000,9003]}") ","
                          DNAT("10.88.0.2", "{\"range\":[70,73]}")))) == 0);
    EXPECT(g_forwards == 4 && forwards(17, 9000, "10.88.0.2", 70, 0) && forwards(17, 9003, "10.88.0.2", 73, 0));
    /* No room for the last of three: none of them stays. */
    g_room = 6;
    EXPECT(apply(DOC(RULE("add", D, MATCH("dport", "tcp", "{\"range\":[1,3]}") "," DNAT("10.88.0.2", "{\"range\":[1,3]}")))) == 1);
    EXPECT(strstr(g_err, "no room") != NULL && g_forwards == 4);
    /* A document that trades one for another gives the first back when the second is refused. */
    g_room = 4;
    EXPECT(apply(DOC(DELETE_RULE(D, "1") "," RULE("add", D, MATCH("dport", "tcp", "{\"range\":[1,5]}") ","
                                                  DNAT("10.88.0.2", "{\"range\":[1,5]}")))) == 1);
    EXPECT(g_forwards == 4 && forwards(17, 9002, "10.88.0.2", 72, 0));
}

static void test_order(void)
{
    fresh();
    EXPECT(apply(DOC(RULE("add", "A", JUMP("1")) "," RULE("add", "B", JUMP("2")) "," RULE("insert", "B", JUMP("3")) ","
                     RULE("insert", "C", JUMP("4")))) == 0);
    list("netavark");
    const char *at[5];
    for (unsigned i = 1; i < 5; i++) {
        char want[16];
        snprintf(want, sizeof(want), "get\":\"%u\"", i);
        at[i] = strstr(g_out, want);
        EXPECT(at[i] != NULL);
    }
    EXPECT(at[1] < at[3] && at[3] < at[2] && at[2] < at[4]);
}

#define DEEP8 "[[[[[[[["
#define PEED8 "]]]]]]]]"

static void test_refused(void)
{
    static const struct {
        const char *doc, *why;
    } bad[] = {
        { DOC(RULE("add", D, MATCH("daddr", "ip", "\"10.0.2.15\"") "," MATCH("dport", "tcp", "80") "," DNAT("10.88.0.2", "80"))), "not on another address" },
        { DOC(RULE("add", D, MATCH("saddr", "ip", "\"127.0.0.1\"") "," MATCH("dport", "tcp", "80") "," DNAT("10.88.0.2", "80"))), "not on another address" },
        { DOC(RULE("add", "NETAVARK-HOSTPORT-DNAT", MATCH("saddr", "ip", "\"10.0.2.9\"") "," MATCH("dport", "tcp", "80") "," JUMP(D))), "not on another address" },
        { DOC(RULE("add", "PREROUTING", MATCH("saddr", "ip", "\"10.0.2.9\"") "," JUMP("NETAVARK-HOSTPORT-DNAT"))), "not on another address" },
        { DOC("{\"add\":{\"chain\":{\"family\":\"inet\",\"table\":\"netavark\",\"name\":\"INPUT\",\"policy\":\"drop\"}}}"), "a chain that drops" },
        { DOC("{\"add\":{\"chain\":{\"family\":\"inet\",\"table\":\"filter\",\"name\":\"INPUT\"}}}"), "another name than netavark" },
        { DOC("{\"add\":{\"rule\":{\"family\":\"inet\",\"table\":\"filter\",\"chain\":\"INPUT\",\"expr\":[{\"accept\":null}]}}}"), "another name than netavark" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("fd00::2", "80"))), "only IPv4" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("10.88.0.256", "80"))), "only IPv4" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("10.88.0.2.1", "80"))), "only IPv4" },
        { DOC(RULE("add", D, MATCH("dport", "sctp", "80") "," DNAT("10.88.0.2", "80"))), "TCP or UDP" },
        { DOC(RULE("add", D, DNAT("10.88.0.2", "80"))), "TCP or UDP" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "0") "," DNAT("10.88.0.2", "80"))), "TCP or UDP" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "65536") "," DNAT("10.88.0.2", "80"))), "TCP or UDP" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "{\"range\":[5,4]}") "," DNAT("10.88.0.2", "80"))), "TCP or UDP" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "{\"range\":[1,2]}") "," DNAT("10.88.0.2", "80"))), "as many ports" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "{\"range\":[1,65]}") "," DNAT("10.88.0.2", "{\"range\":[1,65]}"))), "too many" },
        { DOC(RULE("add", "NETAVARK-ISOLATION-1", JUMP("X"))), "isolate" },
        { DOC(RULE("add", "FORWARD", MATCH("saddr", "ip", "\"1.2.3.4\"") ",{\"drop\":null}")), "vmctl filter" },
        { DOC(RULE("add", "FORWARD", "{\"reject\":null}")), "no counterpart" },
        { DOC("{\"add\":{\"set\":{\"family\":\"inet\",\"table\":\"netavark\",\"name\":\"s\"}}}"), "other than a table" },
        { DOC("{\"add\":{\"table\":{\"family\":\"ip6\",\"name\":\"netavark\"}}}"), "another family" },
        { DOC("{\"reset\":{\"rule\":{}}}"), "other than add" },
        { DOC("7"), "no object" },
        { DOC("{\"add\":7}"), "about nothing" },
        { DOC("{\"add\":{\"rule\":{\"family\":\"inet\",\"table\":\"netavark\",\"chain\":\"c\"}}}"), "without an expression" },
        { DOC(ADD_CHAIN("")), "without a name" },
        { "{\"nftables\":7}", "no list" },
        { "[]", "no list" },
        { "{nftables:[]}", "no JSON" },
        { "{\"nftables\" []}", "no JSON" },
        { "{\"nftables\"=[]}", "no JSON" },
        { "{\"nftables\":[1 2]}", "no JSON" },
        { "{\"nftables\":[1;2]}", "no JSON" },
        { "{\"nftables\":[1,2}", "no JSON" },
        { DOC(DEEP8 DEEP8 DEEP8 DEEP8 "7" PEED8 PEED8 PEED8 PEED8), "no JSON" },
        { DOC(DEEP8 DEEP8 DEEP8 "7" PEED8 PEED8 PEED8), "no object" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("10.88.0.300", "80"))), "only IPv4" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("10-88.0.2", "80"))), "only IPv4" },
        { DOC(RULE("add", D, MATCH("dport", "tcp", "80") "," DNAT("10.88.0", "80"))), "only IPv4" },
        { "", "no JSON" },
        { DOC() " x", "no list" },
    };
    fresh();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        EXPECT(apply(bad[i].doc) == 1);
        if (strstr(g_err, bad[i].why) == NULL)
            fprintf(stderr, "refusal %u says: %s", i, g_err);
        EXPECT(strstr(g_err, bad[i].why) != NULL);
    }
    EXPECT(g_stores == 0 && g_asked == 0);
    /* Kept, since the machine does as much by itself. */
    EXPECT(apply(DOC(RULE("add", "FORWARD", "{\"match\":{\"left\":{\"ct\":{\"key\":\"state\"}},\"right\":\"invalid\",\"op\":\"in\"}},{\"drop\":null}") ","
                     RULE("insert", "NETAVARK-ISOLATION-3", "{\"drop\":null}"))) == 0);
    /* An array in an array, deeper than it follows. */
    char deep[4096] = "{\"nftables\":";
    memset(deep + strlen(deep), '[', 2000);
    EXPECT(apply(deep) == 1);
    static const char *const words[] = { "nft", "list", "ruleset", NULL };
    EXPECT(run("", words) == 2 && strstr(g_err, "usage: nft") == g_err);
}

/* What fails under it: the state, the lock and the device. The forwards are what is written down each time. */
static void test_broken(void)
{
    static const struct {
        const char *what, *why;
    } broken[] = {
        { "/run/nft.lock", "/run/nft.lock: " }, { "lock", "/run/nft.lock" }, { "/run/nft.state", "reading /run/nft.state: " },
        { "read", "reading /run/nft.state: " }, { "/dev/net/tapctl", "reading /dev/net/tapctl: " },
        { "snapshot", "reading /dev/net/tapctl: " }, { "version", "reading /dev/net/tapctl: " },
        { "short", "reading /dev/net/tapctl: " },
        { "/run/nft.state.new", "writing /run/nft.state: " }, { "write", "writing /run/nft.state: " },
    };
    fresh();
    EXPECT(apply(DOC("{\"metainfo\":{\"version\":\"1.1.1\"}},\n" SETUP ",\r\n" PUBLISH("8080", "10.88.0.2", "\n80\r\n"))) == 0);
    EXPECT(g_forwards == 1 && g_stores == 1);
    list("netavark");
    EXPECT(count(g_out, "\n") == 1 && count(g_out, "\r") == 0 && count(g_out, "metainfo") == 1);
    for (unsigned i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        g_broken = broken[i].what;
        EXPECT(apply(DOC(DELETE_RULE(D, "7") "," RULE("add", D, MATCH("dport", "udp", "53") "," DNAT("10.88.0.2", "53")))) == 1);
        EXPECT(strstr(g_err, broken[i].why) != NULL);
        EXPECT(g_stores == 1 && g_forwards == 1 && forwards(6, 8080, "10.88.0.2", 80, 0));
        g_broken = "";
    }
    static const char *const words[] = { "nft", "-j", "list", "table", "inet", "netavark", NULL };
    for (unsigned i = 0; i < 3; i++) {
        g_broken = (const char *const[]){ "read", "snapshot", "/dev/net/tapctl" }[i];
        EXPECT(run("", words) == 1 && g_out[0] == '\0');
    }
    g_broken = "";
    /* More rules than there is room for: the document is refused, and those that are there stay. */
    static char large[ROOM + 2], name[600001];
    memset(name, 'x', sizeof(name) - 1);
    snprintf(large, sizeof(large), DOC(RULE("add", D, JUMP("%s"))), name);
    EXPECT(apply(large) == 0 && g_stores == 2);
    EXPECT(apply(large) == 1 && strstr(g_err, "too many rules") != NULL && g_stores == 2);
    memset(large + strlen(large), ' ', sizeof(large) - strlen(large) - 1);
    EXPECT(strlen(large) == ROOM + 1 && apply(large) == 1 && strstr(g_err, "reading the document") != NULL);
}

/* Every document cut short, and every byte of one changed: it ends, and what is not whole changes nothing. */
static void test_cut(void)
{
    static const char doc[] = DOC(SETUP "," PUBLISH("8080", "10.88.0.2", "80"));
    char some[sizeof(doc)];
    fresh();
    for (size_t n = 0; n < sizeof(doc) - 1; n++) {
        memcpy(some, doc, n);
        some[n] = '\0';
        EXPECT(apply(some) == 1);
    }
    EXPECT(g_stores == 0 && g_asked == 0);
    for (size_t n = 0; n < sizeof(doc) - 1; n++)
        for (const char *p = "\"\\{}[],:0 \n\xff"; *p != '\0'; p++) {
            memcpy(some, doc, sizeof(doc));
            some[n] = *p;
            fresh();
            int rc = apply(some);
            EXPECT((rc == 0) == (g_stores == 1) && (rc == 0 || g_forwards == 0));
        }
}

static const struct host_test tests[] = {
    { "ports published, listed and taken away", test_published },
    { "the ways to a published port", test_ways },
    { "ports that went with their network", test_gone },
    { "ranges, and a machine that is full", test_ranges },
    { "the order of rules", test_order },
    { "what is refused", test_refused },
    { "what fails under it", test_broken },
    { "documents cut short or changed", test_cut },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
