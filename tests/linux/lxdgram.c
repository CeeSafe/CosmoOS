/*
 * lxdgram.c - What a datagram came with, by whom it is to be sent, and what
 * the network said of the ones that failed: ip(7), ipv6(7), socket(7) and
 * recvmsg(2)'s control messages (docs/compat/linux/testing.md). Freestanding,
 * and passes on Linux too, where the parts about IPv6 are left out if that
 * kernel has none.
 *   came     address and interface it came to, limit, class of service, time
 *   came6    the same of IPv6; of IPv4 on a socket for both; asked for on it
 *   room     too little room for what there is to say
 *   sends    a message's own source, limit and class; what it may not name
 *   sends6   the same of IPv6
 *   failed   a refusal, with the packet it is about, connected or not
 *   failed6  the same of IPv6
 *   whole    how large packets are treated, and the way's width
 */

#include "lxabi.h"

enum { INET = 2, INET6 = 10, DGRAM = 2, CLOEXEC = 02000000, NONBLOCK = 04000 };
enum { SOCKET = 1, IP = 0, IPV6 = 41, SO_ERROR = 4, SO_TIMESTAMP = 29, SO_TIMESTAMPNS = 35 };
enum { TOS = 1, TTL = 2, PKTINFO = 8, MTU_DISCOVER = 10, RECVERR = 11, RECVTTL = 12, RECVTOS = 13, MTU = 14 };
enum { V6_MTU_DISCOVER = 23, V6_MTU = 24, V6_RECVERR = 25, V6_ONLY = 26, V6_RECVPKTINFO = 49, V6_PKTINFO = 50,
       V6_RECVHOPS = 51, V6_HOPS = 52, V6_RECVCLASS = 66, V6_CLASS = 67 };
enum { M_CTRUNC = 8, M_TRUNC = 0x20, M_DONTWAIT = 0x40, M_ERRQUEUE = 0x2000 };
enum { E_AGAIN = 11, E_NODEV = 19, E_INVAL = 22, E_NOPROTOOPT = 92, E_NETUNREACH = 101, E_NOTCONN = 107,
       E_CONNREFUSED = 111 };
enum { IN = 1, ERR = 8 };

struct name { uint16_t family, port; uint32_t word[6]; };       /* a sockaddr_in or a sockaddr_in6 */
struct chdr { uint64_t len; int32_t level, type; };
struct msg { void *name; uint32_t namelen; struct lx_iovec *iov; uint64_t iovlen; void *control; uint64_t controllen;
             int32_t flags; };
struct fault { uint32_t err; uint8_t origin, type, code, pad; uint32_t info, data; struct name from; };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxdgram: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static char g_data[64];
static struct name g_from;
static union { struct chdr h; char b[512]; } g_ctl;
static struct msg g_msg;

static int port_of(int s)
{
    struct name n;
    int len = sizeof(n);
    CHECK(sc3(LX_getsockname, s, &n, &len) == 0);
    return n.port;
}

/* 127.0.0.`last` or ::1 (`last` 1), ::ffff:127.0.0.1 (`last` 0), port as it lies. */
static struct name at4(int last, int port)
{
    struct name n = { INET, (uint16_t)port, { 0x7fu | (uint32_t)last << 24 } };
    return n;
}
static struct name at6(int last, int port)
{
    struct name n = { INET6, (uint16_t)port, { 0 } };
    n.word[4] = last ? 0x01000000u : 0x0100007fu;
    n.word[3] = last ? 0 : 0xffff0000u;
    return n;
}
#define SIZE(n) ((n)->family == INET ? 16 : 28)

static int opened(int family)
{
    int s = (int)sc3(LX_socket, family, DGRAM | CLOEXEC, 0);
    struct name n = { (uint16_t)family, 0, { 0 } };
    CHECK(s >= 0 && sc3(LX_bind, s, &n, SIZE(&n)) == 0);
    return s;
}

static long set(int s, int level, int opt, int v) { return sc5(LX_setsockopt, s, level, opt, &v, 4); }
static long get(int s, int level, int opt)
{
    int v = -1, len = 4;
    long rc = sc5(LX_getsockopt, s, level, opt, &v, &len);
    return rc < 0 ? rc : v;
}

static long received(int s, uint64_t room, int flags)
{
    static struct lx_iovec iov;
    iov.iov_base = (uintptr_t)g_data;
    iov.iov_len = sizeof(g_data);
    for (unsigned i = 0; i < sizeof(g_ctl.b); i++)
        g_ctl.b[i] = 0x55;
    g_msg = (struct msg){ &g_from, sizeof(g_from), &iov, 1, g_ctl.b, room, 0 };
    return sc3(LX_recvmsg, s, &g_msg, flags);
}

/* The next message's control data of one kind, or null. */
static void *said(int level, int type, unsigned size)
{
    for (uint64_t at = 0; at + sizeof(struct chdr) <= g_msg.controllen;) {
        struct chdr *c = (void *)(g_ctl.b + at);
        if (c->len < sizeof(*c))
            return 0;
        if (c->level == level && c->type == type)
            return c->len == sizeof(*c) + size ? (void *)(c + 1) : 0;
        at += (c->len + 7) & ~7ull;
    }
    return 0;
}
static int number(int level, int type)
{
    int *v = said(level, type, 4);
    return v ? *v : -1;
}

static long sent(int s, const struct name *to, const void *control, uint64_t len)
{
    struct lx_iovec iov = { (uintptr_t)"ping", 4 };
    struct msg m = { (void *)(uintptr_t)to, to ? (uint32_t)SIZE(to) : 0, &iov, 1, (void *)(uintptr_t)control, len, 0 };
    return sc3(LX_sendmsg, s, &m, 0);
}

static int ready(int s, int events)
{
    struct { int fd; short events, revents; } p = { s, (short)events, 0 };
    struct { long s, ns; } t = { 2, 0 };
    long n = sc5(LX_ppoll, &p, 1, &t, 0, 8);
    return n <= 0 ? (int)n : p.revents;
}

static long long now(void)
{
    struct { long s, ns; } t = { 0, 0 };
    sc2(LX_clock_gettime, 0, &t);
    return t.s * 1000000000ll + t.ns;
}

static void came(void)
{
    int a = opened(INET), b = opened(INET);
    struct name to = at4(2, port_of(b));
    static const int opts[] = { PKTINFO, RECVTTL, RECVTOS };
    for (int i = 0; i < 3; i++) {
        CHECK(get(b, IP, opts[i]) == 0 && set(b, IP, opts[i], 7) == 0 && get(b, IP, opts[i]) == 1);
        CHECK(set(b, IP, opts[i], 0) == 0 && get(b, IP, opts[i]) == 0);
    }
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 512, 0) == 4 && g_msg.controllen == 0 && g_msg.flags == 0);
    for (int i = 0; i < 3; i++)
        CHECK(set(b, IP, opts[i], 1) == 0);
    CHECK(set(b, SOCKET, SO_TIMESTAMPNS, 1) == 0 && get(b, SOCKET, SO_TIMESTAMPNS) == 1);
    CHECK(set(a, IP, TTL, 33) == 0 && set(a, IP, TOS, 0x28) == 0);
    long long before = now();
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 512, 0) == 4 && g_from.port == port_of(a));
    struct { int index; uint32_t spec, addr; } *p = said(IP, PKTINFO, 12);
    CHECK(p && p->index == 1 && p->addr == to.word[0] && p->spec == to.word[0]);
    CHECK(number(IP, TTL) == 33);
    uint8_t *tos = said(IP, TOS, 1);
    CHECK(tos && *tos == 0x28);
    struct { long s, ns; } *t = said(SOCKET, SO_TIMESTAMPNS, 16);
    CHECK(t && t->s * 1000000000ll + t->ns >= before - 1000000 && t->s * 1000000000ll + t->ns <= now() + 1000000);
    /* One kind of time at once; a byte's worth of an option of IPv4's. */
    CHECK(set(b, SOCKET, SO_TIMESTAMP, 1) == 0 && get(b, SOCKET, SO_TIMESTAMPNS) == 0);
    unsigned char no = 0;
    CHECK(sc5(LX_setsockopt, b, IP, RECVTTL, &no, 1) == 0 && get(b, IP, RECVTTL) == 0);
    before = now();
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 512, 0) == 4 && !said(IP, TTL, 4));
    CHECK(!said(SOCKET, SO_TIMESTAMPNS, 16));
    t = said(SOCKET, SO_TIMESTAMP, 16);
    CHECK(t && t->ns < 1000000 && t->s * 1000000ll + t->ns >= before / 1000 - 1000);
    CHECK(set(b, SOCKET, SO_TIMESTAMP, 0) == 0 && get(b, SOCKET, SO_TIMESTAMP) == 0);
    sc1(LX_close, a);
    sc1(LX_close, b);
}

static void came6(void)
{
    int a = opened(INET6), b = opened(INET6), c = opened(INET);
    struct name to = at6(1, port_of(b)), four = at4(1, port_of(b));
    static const int opts[] = { V6_RECVPKTINFO, V6_RECVHOPS, V6_RECVCLASS };
    for (int i = 0; i < 3; i++)
        CHECK(get(b, IPV6, opts[i]) == 0 && set(b, IPV6, opts[i], 1) == 0 && get(b, IPV6, opts[i]) == 1);
    CHECK(set(a, IPV6, 16, 44) == 0 && set(a, IPV6, V6_CLASS, 0x48) == 0);
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 512, 0) == 4);
    struct { uint32_t addr[4]; int index; } *p = said(IPV6, V6_PKTINFO, 20);
    CHECK(p && p->index == 1 && p->addr[0] == 0 && p->addr[2] == 0 && p->addr[3] == 0x01000000u);
    CHECK(number(IPV6, V6_HOPS) == 44 && number(IPV6, V6_CLASS) == 0x48);
    /* IPv4's datagram: its address in IPv6's way, and the rest only as IPv4's options ask for it. */
    CHECK(sent(c, &four, 0, 0) == 4 && received(b, 512, 0) == 4 && g_from.family == INET6);
    p = said(IPV6, V6_PKTINFO, 20);
    CHECK(p && p->index == 1 && p->addr[2] == 0xffff0000u && p->addr[3] == 0x0100007fu);
    CHECK(!said(IPV6, V6_HOPS, 4) && !said(IPV6, V6_CLASS, 4) && !said(IP, TTL, 4));
    CHECK(set(b, IP, RECVTTL, 1) == 0 && set(b, IPV6, V6_RECVPKTINFO, 0) == 0);
    CHECK(sent(c, &four, 0, 0) == 4 && received(b, 512, 0) == 4 && number(IP, TTL) == 64);
    CHECK(!said(IPV6, V6_PKTINFO, 20));
    CHECK(set(c, IPV6, V6_RECVPKTINFO, 1) == -E_NOPROTOOPT);
    sc1(LX_close, a);
    sc1(LX_close, b);
    sc1(LX_close, c);
}

static void room(void)
{
    int a = opened(INET), b = opened(INET);
    struct name to = at4(1, port_of(b));
    CHECK(set(b, IP, PKTINFO, 1) == 0 && set(b, IP, RECVTTL, 1) == 0);
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 0, 0) == 4 && g_msg.flags == M_CTRUNC && g_msg.controllen == 0);
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 12, 0) == 4 && g_msg.flags == M_CTRUNC && g_msg.controllen == 0);
    /* A header and a part of the address; the first whole and nothing of the second; both. */
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 20, 0) == 4 && g_msg.flags == M_CTRUNC && g_msg.controllen == 20 &&
          g_ctl.h.len == 20 && g_ctl.b[20] == 0x55);
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 32, 0) == 4 && g_msg.flags == M_CTRUNC && g_msg.controllen == 32 &&
          said(IP, PKTINFO, 12) && g_ctl.b[32] == 0x55);
    CHECK(sent(a, &to, 0, 0) == 4 && received(b, 52, 0) == 4 && g_msg.flags == 0 && number(IP, TTL) == 64);
    /* recvfrom has no room for any of it, and does not say so. */
    CHECK(sent(a, &to, 0, 0) == 4 && sc6(LX_recvfrom, b, g_data, 64, 0, 0, 0) == 4);
    sc1(LX_close, a);
    sc1(LX_close, b);
}

/* One control message, `size` bytes of data. */
static struct { struct chdr h; uint32_t w[8]; } g_one;
static const void *one(int level, int type, unsigned size, uint32_t w0, uint32_t w1, uint32_t w3, uint32_t w4)
{
    g_one.h = (struct chdr){ sizeof(struct chdr) + size, level, type };
    g_one.w[0] = w0;
    g_one.w[1] = w1;
    g_one.w[2] = 0;
    g_one.w[3] = w3;
    g_one.w[4] = w4;
    return &g_one;
}

static void sends(void)
{
    int a = opened(INET), b = opened(INET);
    struct name to = at4(1, port_of(b));
    CHECK(set(b, IP, RECVTTL, 1) == 0 && set(b, IP, RECVTOS, 1) == 0);
    /* In that place: the interface, then the source, then what is not read. */
    CHECK(sent(a, &to, one(IP, PKTINFO, 12, 0, 0x0300007f, 0, 0), 28) == 4 && received(b, 512, 0) == 4 &&
          g_from.word[0] == 0x0300007f);
    CHECK(sent(a, &to, one(IP, PKTINFO, 12, 1, 0, 0, 0), 28) == 4 && received(b, 512, 0) == 4 &&
          g_from.word[0] == 0x0100007f);
    CHECK(sent(a, &to, one(IP, TTL, 4, 9, 0, 0, 0), 20) == 4 && received(b, 512, 0) == 4 && number(IP, TTL) == 9);
    CHECK(sent(a, &to, one(IP, TOS, 4, 0x10, 0, 0, 0), 20) == 4 && received(b, 512, 0) == 4 &&
          *(uint8_t *)said(IP, TOS, 1) == 0x10 && number(IP, TTL) == 64);
    CHECK(sent(a, &to, one(IP, PKTINFO, 12, 0, 0x01020304, 0, 0), 28) == -E_NETUNREACH); /* not ours */
    CHECK(sent(a, &to, one(IP, PKTINFO, 12, 9999, 0, 0, 0), 28) == -E_NODEV);
    CHECK(sent(a, &to, one(IP, PKTINFO, 8, 0, 0, 0, 0), 24) == -E_INVAL);
    CHECK(sent(a, &to, one(IP, TTL, 4, 0, 0, 0, 0), 20) == -E_INVAL);
    CHECK(sent(a, &to, one(IP, TTL, 4, 256, 0, 0, 0), 20) == -E_INVAL);
    CHECK(sent(a, &to, one(IP, 99, 4, 0, 0, 0, 0), 20) == -E_INVAL);
    CHECK(sent(a, &to, one(IP, TTL, 4, 9, 0, 0, 0), 19) == -E_INVAL);                   /* longer than its room */
    CHECK(sent(a, &to, one(777, 1, 4, 0, 0, 0, 0), 20) == 4 && received(b, 512, 0) == 4);  /* another's: not read */
    sc1(LX_close, a);
    sc1(LX_close, b);
}

static void sends6(void)
{
    int a = opened(INET6), b = opened(INET6);
    struct name to = at6(1, port_of(b));
    CHECK(set(b, IPV6, V6_RECVHOPS, 1) == 0 && set(b, IPV6, V6_RECVCLASS, 1) == 0);
    CHECK(sent(a, &to, one(IPV6, V6_PKTINFO, 20, 0, 0, 0x01000000, 1), 36) == 4 && received(b, 512, 0) == 4 &&
          g_from.word[4] == 0x01000000 && number(IPV6, V6_HOPS) == 64);
    CHECK(sent(a, &to, one(IPV6, V6_HOPS, 4, 7, 0, 0, 0), 20) == 4 && received(b, 512, 0) == 4 &&
          number(IPV6, V6_HOPS) == 7);
    CHECK(sent(a, &to, one(IPV6, V6_CLASS, 4, 0x20, 0, 0, 0), 20) == 4 && received(b, 512, 0) == 4 &&
          number(IPV6, V6_CLASS) == 0x20);
    CHECK(sent(a, &to, one(IPV6, V6_HOPS, 4, (uint32_t)-1, 0, 0, 0), 20) == 4 && received(b, 512, 0) == 4 &&
          number(IPV6, V6_HOPS) == 64);
    CHECK(sent(a, &to, one(IPV6, V6_PKTINFO, 20, 0x20010db8, 0, 5, 0), 36) == -E_INVAL);
    CHECK(sent(a, &to, one(IPV6, V6_PKTINFO, 20, 0, 0, 0, 9999), 36) == -E_NODEV);
    CHECK(sent(a, &to, one(IPV6, V6_HOPS, 4, 256, 0, 0, 0), 20) == -E_INVAL);
    CHECK(sent(a, &to, one(IPV6, 199, 4, 0, 0, 0, 0), 20) == -E_INVAL);
    sc1(LX_close, a);
    sc1(LX_close, b);
}

/* What came of four bytes to a port that nobody holds. */
static void refused(int s, int level, int type, int origin, int icmp_type, int icmp_code, const struct name *to)
{
    CHECK((ready(s, 0) & ERR) != 0);
    CHECK(received(s, 512, M_ERRQUEUE) == 4 && g_data[0] == 'p' && g_data[3] == 'g');
    CHECK(g_msg.flags == M_ERRQUEUE && g_from.port == to->port && g_from.family == to->family);
    CHECK(g_from.word[0] == to->word[0] && (to->family == INET || g_from.word[4] == to->word[4]));
    unsigned size = level == IP ? 32 : 44;
    struct fault *f = said(level, type, size);
    CHECK(f && f->err == E_CONNREFUSED && f->origin == origin && f->type == icmp_type && f->code == icmp_code);
    CHECK(f && f->info == 0 && f->data == 0 && f->from.family == to->family && f->from.port == 0);
    CHECK(f && f->from.word[level == IP ? 0 : 4] == to->word[level == IP ? 0 : 4]);
    CHECK(received(s, 512, M_ERRQUEUE) == -E_AGAIN);
    CHECK(get(s, SOCKET, SO_ERROR) == 0);                    /* the one reported there is not reported twice */
}

static void failed(void)
{
    int a = opened(INET), b = opened(INET);
    struct name to = at4(1, port_of(b));
    sc1(LX_close, b);
    CHECK(get(a, IP, RECVERR) == 0 && sent(a, &to, 0, 0) == 4);
    CHECK(ready(a, IN) == 0 && received(a, 512, M_ERRQUEUE) == -E_AGAIN);     /* nobody asked, and not connected */
    CHECK(set(a, IP, RECVERR, 1) == 0 && get(a, IP, RECVERR) == 1);
    CHECK(sent(a, &to, 0, 0) == 4);
    refused(a, IP, RECVERR, 2, 3, 3, &to);
    CHECK(sc3(LX_connect, a, &to, 16) == 0 && sent(a, 0, 0, 0) == 4);
    refused(a, IP, RECVERR, 2, 3, 3, &to);
    /* The error is the next call's too, once, and the queue keeps it until it is read or not wanted. */
    CHECK(sent(a, 0, 0, 0) == 4 && (ready(a, 0) & ERR) != 0);
    CHECK(received(a, 512, M_DONTWAIT) == -E_CONNREFUSED && received(a, 512, M_DONTWAIT) == -E_AGAIN);
    CHECK((ready(a, 0) & ERR) != 0);
    CHECK(set(a, IP, RECVERR, 0) == 0 && received(a, 512, M_ERRQUEUE) == -E_AGAIN);
    /* The answer's own limit, for one who asks. */
    CHECK(set(a, IP, RECVERR, 1) == 0 && set(a, IP, RECVTTL, 1) == 0 && sent(a, 0, 0, 0) == 4);
    CHECK((ready(a, 0) & ERR) != 0 && received(a, 512, M_ERRQUEUE) == 4 && number(IP, TTL) == 64);
    sc1(LX_close, a);
}

static void failed6(void)
{
    int a = opened(INET6), b = opened(INET6);
    struct name to = at6(1, port_of(b)), four = at6(0, port_of(b));
    sc1(LX_close, b);
    CHECK(set(a, IPV6, V6_RECVERR, 1) == 0 && get(a, IPV6, V6_RECVERR) == 1);
    CHECK(sent(a, &to, 0, 0) == 4);
    refused(a, IPV6, V6_RECVERR, 3, 1, 4, &to);
    CHECK(set(a, IP, RECVERR, 1) == 0 && sent(a, &four, 0, 0) == 4);
    refused(a, IPV6, V6_RECVERR, 2, 3, 3, &four);
    sc1(LX_close, a);
}

static void whole(void)
{
    int a = opened(INET), b = opened(INET), c = (int)sc3(LX_socket, INET6, DGRAM | CLOEXEC, 0);
    struct name to = at4(1, port_of(b)), six = at6(1, to.port);
    CHECK(get(a, IP, MTU_DISCOVER) == 1 && set(a, IP, MTU_DISCOVER, 6) == -E_INVAL);
    for (int i = 0; i <= 5; i++)
        CHECK(set(a, IP, MTU_DISCOVER, i) == 0 && get(a, IP, MTU_DISCOVER) == i);
    CHECK(set(a, IP, MTU_DISCOVER, 2) == 0 && sent(a, &to, 0, 0) == 4 && received(b, 0, 0) == 4);
    CHECK(get(a, IP, MTU) == -E_NOTCONN && sc3(LX_connect, a, &to, 16) == 0 && get(a, IP, MTU) >= 1280);
    if (c >= 0) {
        CHECK(get(c, IPV6, V6_MTU_DISCOVER) == 1 && set(c, IPV6, V6_MTU_DISCOVER, 2) == 0);
        CHECK(get(c, IPV6, V6_MTU_DISCOVER) == 2 && set(c, IPV6, V6_MTU_DISCOVER, -1) == -E_INVAL);
        CHECK(get(c, IPV6, V6_MTU) == -E_NOTCONN && sc3(LX_connect, c, &six, 28) == 0 && get(c, IPV6, V6_MTU) >= 1280);
    }
    sc1(LX_close, a);
    sc1(LX_close, b);
    if (c >= 0)
        sc1(LX_close, c);
}

int main(int argc, char **argv)
{
    static void (*const parts[])(void) = { came, came6, room, sends, sends6, failed, failed6, whole };
    static const char *const names[] = { "came", "came6", "room", "sends", "sends6", "failed", "failed6", "whole" };
    (void)argc;
    (void)argv;
    int bad = 0, six = (int)sc3(LX_socket, INET6, DGRAM | CLOEXEC, 0);
    for (int i = 0; i < 8; i++) {
        g_failed = 0;
        if (six == -97 && (i == 1 || i == 4 || i == 6)) {
            lx_puts("lxdgram: no IPv6 for ");
            lx_puts(names[i]);
            lx_puts("\n");
            continue;
        }
        parts[i]();
        bad |= g_failed;
        if (!g_failed) {
            lx_puts("lxdgram: ");
            lx_puts(names[i]);
            lx_puts(" ok\n");
        }
    }
    lx_puts(bad ? "lxdgram: FAIL\n" : "lxdgram: ok\n");
    return bad;
}
