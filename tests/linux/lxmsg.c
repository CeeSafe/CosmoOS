/*
 * lxmsg.c - What programs ask of one send or receive, and of a socket's
 * waits (docs/compat/linux/testing.md): servers look at a request before
 * they read it, HTTP clients and databases set time limits, resolvers send
 * two questions in one call. Freestanding, and passes on Linux too.
 *   peek    MSG_PEEK on streams and datagrams, inet and unix
 *   wait    MSG_DONTWAIT and MSG_WAITALL
 *   trunc   MSG_TRUNC: a datagram's whole length, a stream's bytes thrown away
 *   limits  SO_RCVTIMEO and SO_SNDTIMEO: receive, accept and send
 *   many    sendmmsg and recvmmsg
 *   close   SO_LINGER, and SO_BROADCAST before a broadcast
 *   both    an IPv6 socket that serves IPv4 too, and one that does not
 *   share   one port held by several sockets, and by a server that starts
 *           again while its old connections live
 *   marks   IP_TTL, IP_TOS and IPv6's two, seen in what arrives
 *   pings   a ping socket (SOCK_DGRAM of ICMP): who may have one, and its answers
 *   queue   SO_RCVBUF and SO_SNDBUF of a datagram socket
 *   room    recvmsg with room for descriptors that brings none
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_socketpair N(53, 199)
#define NR_sendmmsg N(307, 269)
#define NR_recvmmsg N(299, 243)
#define NR_getsockname N(51, 204)
#define NR_getpeername N(52, 205)

enum { UNIX = 1, INET = 2, INET6 = 10, STREAM = 1, DGRAM = 2, SOL_SOCKET = 1, SO_REUSEADDR = 2, SO_BROADCAST = 6,
       SO_LINGER = 13, SO_REUSEPORT = 15, SO_RCVTIMEO = 20, SO_SNDTIMEO = 21, IPPROTO_IPV6 = 41, V6ONLY = 26 };
enum { RAW = 3, SO_SNDBUF = 7, SO_RCVBUF = 8, IPPROTO_IP = 0, IPPROTO_ICMP = 1, IP_TOS = 1, IP_TTL = 2, HOPS = 16,
       TCLASS = 67 };
enum { OOB = 1, PEEK = 2, TRUNC = 0x20, DONTWAIT = 0x40, WAITALL = 0x100, ERRQUEUE = 0x2000, WAITFORONE = 0x10000 };
enum { E_AGAIN = 11, E_ACCES = 13, E_FAULT = 14, E_INVAL = 22, E_DOM = 33, E_OPNOTSUPP = 95, E_ADDRINUSE = 98,
       E_NETUNREACH = 101, E_CONNRESET = 104, E_CONNREFUSED = 111 };

struct inet { uint16_t family, port; uint32_t addr; uint8_t zero[8]; };
struct inet6 { uint16_t family, port; uint32_t flow; uint8_t addr[16]; uint32_t scope; };
struct vec { void *base; size_t len; };
struct msg {
    void *name;
    uint32_t namelen;
    struct vec *iov;
    size_t iovlen;
    void *control;
    size_t controllen;
    int flags;
};
struct mmsg { struct msg hdr; uint32_t len; };
struct ts { long sec, frac; };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxmsg: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static int same(const char *a, const char *b, long n)
{
    for (long i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static long now_ms(void)
{
    struct ts t;
    sc2(LX_clock_gettime, 1, &t);
    return t.sec * 1000 + t.frac / 1000000;
}

static void pause_ms(long ms)
{
    struct ts t = { ms / 1000, ms % 1000 * 1000000 };
    sc2(LX_nanosleep, &t, 0);
}

static long put(int s, const char *p, long n, int flags) { return sc6(LX_sendto, s, p, n, flags, 0, 0); }
static long take(int s, char *p, long n, int flags) { return sc6(LX_recvfrom, s, p, n, flags, 0, 0); }
static long limit(int s, int opt, long ms)
{
    struct ts t = { ms / 1000, ms % 1000 * 1000 };
    return sc5(LX_setsockopt, s, SOL_SOCKET, opt, &t, sizeof(t));
}

/* A socket on 127.0.0.1 at a port of the kernel's choice, and the port's address. */
static int bound(int type, struct inet *at)
{
    int s = (int)sc3(LX_socket, INET, type, 0);
    uint32_t len = sizeof(*at);
    *at = (struct inet){ .family = INET, .addr = 0x0100007f };
    CHECK(s >= 0 && sc3(LX_bind, s, at, sizeof(*at)) == 0 && sc3(NR_getsockname, s, at, &len) == 0);
    return s;
}

/* Two connected sockets: `kind` 0 and 1 streams over TCP and unix, 2 and 3 datagrams over UDP and unix. */
static void couple(int kind, int p[2])
{
    struct inet a, b;
    p[0] = p[1] = -1;
    if (kind & 1) {
        CHECK(sc4(NR_socketpair, UNIX, kind == 1 ? STREAM : DGRAM, 0, p) == 0);
    } else if (kind == 0) {
        int l = bound(STREAM, &a);
        CHECK(sc2(LX_listen, l, 1) == 0);
        p[0] = (int)sc3(LX_socket, INET, STREAM, 0);
        CHECK(sc3(LX_connect, p[0], &a, sizeof(a)) == 0);
        p[1] = (int)sc4(LX_accept4, l, 0, 0, 0);
        sc1(LX_close, l);
    } else {
        p[0] = bound(DGRAM, &a);
        p[1] = bound(DGRAM, &b);
        CHECK(sc3(LX_connect, p[0], &b, sizeof(b)) == 0 && sc3(LX_connect, p[1], &a, sizeof(a)) == 0);
    }
    CHECK(p[0] >= 0 && p[1] >= 0);
}

static void uncouple(int p[2])
{
    sc1(LX_close, p[0]);
    sc1(LX_close, p[1]);
}

static void peek(void)
{
    for (int kind = 0; kind < 4; kind++) {
        int p[2];
        char b[16] = { 0 }, c[4] = { 0 };
        struct vec v[2] = { { b, 3 }, { c, 4 } };
        struct msg m = { .iov = v, .iovlen = 2 };
        couple(kind, p);
        CHECK(put(p[0], "request", 7, 0) == 7);
        CHECK(take(p[1], b, 3, PEEK) == 3 && same(b, "req", 3));       /* waits for it, over loopback */
        b[0] = 0;
        CHECK(sc3(LX_recvmsg, p[1], &m, PEEK) == 7 && same(b, "req", 3) && same(c, "uest", 4) && m.flags == 0);
        CHECK(take(p[1], b, 16, PEEK | DONTWAIT) == 7);
        CHECK(kind > 1 || take(p[1], b, 0, 0) == 0);                   /* room for nothing: a stream's bytes stay */
        CHECK(take(p[1], b, 16, 0) == 7 && same(b, "request", 7));
        CHECK(take(p[1], b, 16, PEEK | DONTWAIT) == -E_AGAIN);
        uncouple(p);
    }
}

static long child(void)
{
    return sc5(LX_clone, 17 /* SIGCHLD */, 0, 0, 0, 0);
}

static void reap(long c)
{
    int st = -1;
    CHECK(c > 0 && sc4(LX_wait4, c, &st, 0, 0) == c && st == 0);
}

static void wait(void)
{
    for (int kind = 0; kind < 4; kind++) {
        int p[2];
        char b[16];
        couple(kind, p);
        long t = now_ms();
        CHECK(take(p[1], b, 16, DONTWAIT) == -E_AGAIN);
        struct vec v = { b, 16 };
        struct msg m = { .iov = &v, .iovlen = 1 };
        CHECK(sc3(LX_recvmsg, p[1], &m, DONTWAIT) == -E_AGAIN && now_ms() - t < 5000);
        if (kind == 0 || kind == 2)   /* no urgent byte came, and no error is queued */
            CHECK(take(p[1], b, 16, ERRQUEUE) == -E_AGAIN && (kind == 2 || take(p[1], b, 16, OOB) == -E_INVAL));
        uncouple(p);
    }
    for (int kind = 0; kind < 2; kind++) {
        int p[2];
        static char full[70000];
        char b[16];
        struct vec v[2] = { { b, 2 }, { b + 2, 6 } };
        struct msg m = { .iov = v, .iovlen = 2 };
        couple(kind, p);
        /* A send that does not wait takes what there is room for, and then nothing. */
        long n = 0, sent = 0;
        while ((n = put(p[0], full, sizeof(full), DONTWAIT)) > 0)
            sent += n;
        CHECK(n == -E_AGAIN && sent > 0);
        while (sent > 0) {
            n = take(p[1], full, sent < (long)sizeof(full) ? sent : (long)sizeof(full), WAITALL);
            CHECK(n == (sent < (long)sizeof(full) ? sent : (long)sizeof(full)));
            if (n <= 0)
                break;
            sent -= n;
        }
        long c = child();
        if (c == 0) {
            for (int i = 0; i < 5; i++) {   /* four pieces of a whole, then one and the end */
                put(p[0], &"abcd"[i % 4], 4 - i % 4, 0);
                pause_ms(30);
            }
            sc1(LX_exit_group, 0);
        }
        CHECK(take(p[1], b, 4, WAITALL) == 4 && same(b, "abcd", 4));   /* never less than was asked */
        CHECK(sc3(LX_recvmsg, p[1], &m, WAITALL) == 8 && same(b, "bcdcddab", 8));
        sc2(LX_shutdown, p[0], 1);
        reap(c);
        CHECK(take(p[1], b, 16, WAITALL) == 2 && same(b, "cd", 2));    /* less only at the end */
        CHECK(take(p[1], b, 16, WAITALL) == 0);
        uncouple(p);
    }
}

static void trunc(void)
{
    for (int kind = 2; kind < 4; kind++) {
        int p[2];
        char b[16] = { 0 };
        struct vec v = { b, 4 };
        struct msg m = { .iov = &v, .iovlen = 1 };
        couple(kind, p);
        for (int i = 0; i < 4; i++)
            CHECK(put(p[0], "0123456789", 10, 0) == 10);
        CHECK(take(p[1], 0, 0, PEEK | TRUNC) == 10);                   /* how large a buffer it needs */
        CHECK(take(p[1], b, 4, TRUNC) == 10 && same(b, "0123\0", 5));
        CHECK(take(p[1], b, 4, 0) == 4);
        CHECK(sc3(LX_recvmsg, p[1], &m, 0) == 4 && m.flags == TRUNC);
        CHECK(sc3(LX_recvmsg, p[1], &m, TRUNC) == 10 && m.flags == TRUNC);
        uncouple(p);
    }
    int p[2];
    char b[9] = "........";   /* 8 bytes and the string's end, which newer compilers want room for */
    couple(0, p);
    CHECK(put(p[0], "skipkeep", 8, 0) == 8);
    CHECK(take(p[1], b, 4, TRUNC | WAITALL) == 4 && same(b, "........", 8));   /* thrown away, not copied */
    CHECK(take(p[1], b, 4, WAITALL) == 4 && same(b, "keep", 4));
    uncouple(p);
}

static void limits(void)
{
    static char full[70000];
    char b[4];
    for (int kind = 0; kind < 4; kind++) {
        int p[2];
        struct ts t = { 9, 9 };
        uint32_t len = sizeof(t);
        couple(kind, p);
        CHECK(sc5(LX_getsockopt, p[1], SOL_SOCKET, SO_RCVTIMEO, &t, &len) == 0 && t.sec == 0 && t.frac == 0);
        CHECK(limit(p[1], SO_RCVTIMEO, 200) == 0 && limit(p[0], SO_SNDTIMEO, 1500) == 0);
        CHECK(sc5(LX_getsockopt, p[0], SOL_SOCKET, SO_SNDTIMEO, &t, &len) == 0 && len == 16 && t.sec == 1);
        CHECK(t.frac >= 490000 && t.frac <= 510000);                   /* Linux keeps it in its clock's ticks */
        long from = now_ms();
        CHECK(take(p[1], b, 4, 0) == -E_AGAIN && now_ms() - from >= 190 && now_ms() - from < 5000);
        if (kind < 2) {
            CHECK(put(p[0], "ab", 2, 0) == 2);
            from = now_ms();
            CHECK(take(p[1], b, 4, WAITALL) == 2 && now_ms() - from >= 190);   /* what had come by then */
            CHECK(limit(p[0], SO_SNDTIMEO, 200) == 0);
            long n;
            from = now_ms();
            while ((n = put(p[0], full, sizeof(full), 0)) > 0)
                ;
            CHECK(n == -E_AGAIN && now_ms() - from >= 190 && now_ms() - from < 60000);
        }
        t = (struct ts){ 0, 1000000 };
        CHECK(sc5(LX_setsockopt, p[1], SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t)) == -E_DOM);
        CHECK(sc5(LX_setsockopt, p[1], SOL_SOCKET, SO_RCVTIMEO, &t, 8) == -E_INVAL);
        CHECK(limit(p[1], SO_RCVTIMEO, 0) == 0);
        uncouple(p);
    }
    struct inet a;
    int l = bound(STREAM, &a);
    CHECK(sc2(LX_listen, l, 1) == 0 && limit(l, SO_RCVTIMEO, 200) == 0);
    long from = now_ms();
    CHECK(sc4(LX_accept4, l, 0, 0, 0) == -E_AGAIN && now_ms() - from >= 190);
    sc1(LX_close, l);
}

static void many(void)
{
    for (int kind = 2; kind < 4; kind++) {
        int p[2];
        char b[3][8];
        static char one[] = "one", three[] = "three", seven[] = "seven77";
        struct vec out[3] = { { one, 3 }, { three, 5 }, { seven, 7 } }, in[3];
        struct mmsg o[3] = { 0 }, i[3] = { 0 };
        for (int k = 0; k < 3; k++) {
            in[k] = (struct vec){ b[k], 6 };
            o[k].hdr = (struct msg){ .iov = &out[k], .iovlen = 1 };
            i[k].hdr = (struct msg){ .iov = &in[k], .iovlen = 1 };
        }
        couple(kind, p);
        CHECK(sc4(NR_sendmmsg, p[0], o, 2, 0) == 2 && o[0].len == 3 && o[1].len == 5);
        /* The first waits, the rest are what has come: two of three, in
         * one call or in two (here a datagram travels by itself). */
        CHECK(sc5(NR_recvmmsg, p[1], i, 1, 0, 0) == 1 && i[0].len == 3 && same(b[0], "one", 3));
        CHECK(sc4(NR_sendmmsg, p[0], &o[2], 1, 0) == 1);
        CHECK(take(p[1], b[2], 1, PEEK) == 1);
        long n = sc5(NR_recvmmsg, p[1], i, 3, WAITFORONE, 0);
        if (n == 1)
            n += sc5(NR_recvmmsg, p[1], &i[1], 2, WAITFORONE, 0);
        CHECK(n == 2 && i[0].len == 5 && i[1].len == 6);
        CHECK(same(b[0], "three", 5) && same(b[1], "seven7", 6) && i[0].hdr.flags == 0 && i[1].hdr.flags == TRUNC);
        CHECK(sc5(NR_recvmmsg, p[1], i, 3, DONTWAIT, 0) == -E_AGAIN && sc5(NR_recvmmsg, p[1], i, 0, 0, 0) == 0);
        /* One that cannot go does not take back those that did. */
        o[1].hdr.iov = (struct vec *)8;
        CHECK(sc4(NR_sendmmsg, p[0], o, 3, 0) == 1 && sc4(NR_sendmmsg, p[0], &o[1], 1, 0) == -E_FAULT);
        /* The limit is looked at after a message has come. */
        struct ts t = { 0, 1 };
        CHECK(sc5(NR_recvmmsg, p[1], i, 3, 0, &t) == 1 && i[0].len == 3);
        t = (struct ts){ 0, 1000000000 };
        CHECK(sc5(NR_recvmmsg, p[1], i, 3, 0, &t) == -E_INVAL);
        uncouple(p);
    }
}

static void closes(void)
{
    int p[2], got[2] = { 9, 9 };
    uint32_t len = sizeof(got);
    char b[4];
    const int waits[2] = { 1, 5 }, resets[2] = { 1, 0 };
    couple(0, p);
    CHECK(sc5(LX_setsockopt, p[0], SOL_SOCKET, SO_LINGER, waits, sizeof(waits)) == 0);
    CHECK(sc5(LX_getsockopt, p[0], SOL_SOCKET, SO_LINGER, got, &len) == 0 && got[0] == 1 && got[1] == 5);
    CHECK(put(p[0], "last", 4, 0) == 4);
    long from = now_ms();
    CHECK(sc1(LX_close, p[0]) == 0 && now_ms() - from < 4000);         /* no longer than the peer's machine takes */
    CHECK(take(p[1], b, 4, DONTWAIT) == 4 && same(b, "last", 4) && take(p[1], b, 4, DONTWAIT) == 0);
    sc1(LX_close, p[1]);
    couple(0, p);
    CHECK(sc5(LX_setsockopt, p[0], SOL_SOCKET, SO_LINGER, resets, sizeof(resets)) == 0);
    sc1(LX_close, p[0]);
    CHECK(take(p[1], b, 4, 0) == -E_CONNRESET);
    sc1(LX_close, p[1]);

    struct inet all = { .family = INET, .port = 0x0900, .addr = 0xffffffffu };
    int s = (int)sc3(LX_socket, INET, DGRAM, 0), on = 1;
    CHECK(sc6(LX_sendto, s, "x", 1, 0, &all, sizeof(all)) == -E_ACCES);
    CHECK(sc5(LX_setsockopt, s, SOL_SOCKET, SO_BROADCAST, &on, 4) == 0);
    CHECK(sc6(LX_sendto, s, "x", 1, 0, &all, sizeof(all)) != -E_ACCES);   /* 1, or no way there */
    CHECK(put(s, "x", 1, OOB) == -E_OPNOTSUPP);
    sc1(LX_close, s);
}

static int set(int s, int level, int opt, int on) { return (int)sc5(LX_setsockopt, s, level, opt, &on, sizeof(on)); }

static int get(int s, int level, int opt)
{
    int v = -1;
    uint32_t len = sizeof(v);
    return sc5(LX_getsockopt, s, level, opt, &v, &len) == 0 ? v : -1;
}

/* Is `a` ::ffff:127.0.0.1 at this port? */
static int is_mapped_loopback(const struct inet6 *a, uint16_t port)
{
    const char want[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1, 127, 0, 0, 1 };
    return a->family == INET6 && a->port == port && same((const char *)a->addr, want, 16);
}

/* An IPv6 socket at :: and a port of the kernel's choice; `only` as V6ONLY, or -1 to leave it. */
static int bound6(int type, int only, struct inet6 *at)
{
    int s = (int)sc3(LX_socket, INET6, type, 0);
    uint32_t len = sizeof(*at);
    *at = (struct inet6){ .family = INET6 };
    CHECK(s >= 0 && get(s, IPPROTO_IPV6, V6ONLY) == 0 && (only < 0 || set(s, IPPROTO_IPV6, V6ONLY, only) == 0));
    CHECK(sc3(LX_bind, s, at, sizeof(*at)) == 0 && sc3(NR_getsockname, s, at, &len) == 0 && len == sizeof(*at));
    CHECK(set(s, IPPROTO_IPV6, V6ONLY, 1) == -E_INVAL);                /* it has its address */
    return s;
}

static void both(void)
{
    struct inet6 at, peer, name;
    struct inet v4 = { .family = INET, .addr = 0x0100007f }, from;
    uint32_t len = sizeof(peer);
    char b[8];
    int l = bound6(STREAM, -1, &at), c = (int)sc3(LX_socket, INET, STREAM, 0), x = (int)sc3(LX_socket, INET, STREAM, 0);
    CHECK(sc2(LX_listen, l, 4) == 0);
    v4.port = at.port;
    CHECK(sc3(LX_bind, x, &v4, sizeof(v4)) == -E_ADDRINUSE);           /* the port is the IPv6 socket's in both */
    CHECK(sc3(LX_connect, c, &v4, sizeof(v4)) == 0);
    int a = (int)sc4(LX_accept4, l, &peer, &len, 0);
    len = sizeof(from);
    CHECK(a >= 0 && sc3(NR_getsockname, c, &from, &len) == 0 && is_mapped_loopback(&peer, from.port));
    len = sizeof(name);
    CHECK(sc3(NR_getsockname, a, &name, &len) == 0 && is_mapped_loopback(&name, at.port) && len == sizeof(name));
    CHECK(get(a, IPPROTO_IPV6, V6ONLY) == 0 && put(c, "four", 4, 0) == 4 && take(a, b, 4, 0) == 4 && same(b, "four", 4));
    sc1(LX_close, a);
    sc1(LX_close, c);

    /* An IPv6 socket is a client of an IPv4 address too, by the same name. */
    c = (int)sc3(LX_socket, INET6, STREAM, 0);
    CHECK(sc3(LX_connect, c, &name, sizeof(name)) == 0);
    len = sizeof(peer);
    CHECK(sc3(NR_getpeername, c, &peer, &len) == 0 && is_mapped_loopback(&peer, at.port));
    sc1(LX_close, c);
    c = (int)sc3(LX_socket, INET6, STREAM, 0);
    CHECK(set(c, IPPROTO_IPV6, V6ONLY, 1) == 0 && sc3(LX_connect, c, &name, sizeof(name)) == -E_NETUNREACH);
    CHECK(sc3(LX_bind, c, &name, sizeof(name)) == -E_INVAL);
    sc1(LX_close, c);
    sc1(LX_close, l);

    /* One of IPv6 alone leaves the port to IPv4. */
    l = bound6(STREAM, 1, &at);
    v4.port = at.port;
    CHECK(sc2(LX_listen, l, 4) == 0 && sc3(LX_bind, x, &v4, sizeof(v4)) == 0);
    c = (int)sc3(LX_socket, INET, STREAM, 0);
    CHECK(sc3(LX_connect, c, &v4, sizeof(v4)) == -E_CONNREFUSED);
    sc1(LX_close, c);
    sc1(LX_close, x);
    sc1(LX_close, l);

    /* Datagrams: from an IPv4 socket, and back to it. */
    int s = bound6(DGRAM, -1, &at), t = bound(DGRAM, &from);
    v4.port = at.port;
    CHECK(sc6(LX_sendto, t, "ask", 3, 0, &v4, sizeof(v4)) == 3);
    len = sizeof(peer);
    CHECK(sc6(LX_recvfrom, s, b, 8, PEEK, &peer, &len) == 3 && is_mapped_loopback(&peer, from.port));
    len = sizeof(peer);
    CHECK(sc6(LX_recvfrom, s, b, 8, 0, &peer, &len) == 3 && is_mapped_loopback(&peer, from.port));
    CHECK(sc6(LX_sendto, s, "reply", 5, 0, &peer, sizeof(peer)) == 5);
    len = sizeof(from);
    CHECK(sc6(LX_recvfrom, t, b, 8, 0, &from, &len) == 5 && from.family == INET && from.port == at.port);
    sc1(LX_close, s);
    sc1(LX_close, t);
}

static void share(void)
{
    enum { FLOWS = 40 };
    char b[4];
    for (int type = STREAM; type <= DGRAM; type++) {
        struct inet at;
        int one = (int)sc3(LX_socket, INET, type, 0), two = (int)sc3(LX_socket, INET, type, 0);
        int three = (int)sc3(LX_socket, INET, type, 0), c[FLOWS], seen[FLOWS + 1] = { 0 }, owner[FLOWS + 1] = { 0 };
        uint16_t port[FLOWS];
        uint32_t len = sizeof(at);
        at = (struct inet){ .family = INET, .addr = 0x0100007f };
        CHECK(set(one, SOL_SOCKET, SO_REUSEPORT, 1) == 0 && set(two, SOL_SOCKET, SO_REUSEPORT, 5) == 0);
        CHECK(get(two, SOL_SOCKET, SO_REUSEPORT) == 1 && get(three, SOL_SOCKET, SO_REUSEPORT) == 0);
        CHECK(sc3(LX_bind, one, &at, sizeof(at)) == 0 && sc3(NR_getsockname, one, &at, &len) == 0);
        CHECK(sc3(LX_bind, two, &at, sizeof(at)) == 0 && sc3(LX_bind, three, &at, sizeof(at)) == -E_ADDRINUSE);
        if (type == STREAM)
            CHECK(sc2(LX_listen, one, FLOWS) == 0 && sc2(LX_listen, two, FLOWS) == 0);
        for (int i = 0; i < FLOWS; i++) {
            c[i] = (int)sc3(LX_socket, INET, type, 0);
            CHECK(sc3(LX_connect, c[i], &at, sizeof(at)) == 0 && put(c[i], "a", 1, 0) == 1 && put(c[i], "b", 1, 0) == 1);
            struct inet mine;
            len = sizeof(mine);
            CHECK(sc3(NR_getsockname, c[i], &mine, &len) == 0);
            port[i] = mine.port;
        }
        int got[2] = { 0, 0 };
        for (int k = 0; k < 2; k++) {
            int s = k == 0 ? one : two;
            CHECK(limit(s, SO_RCVTIMEO, 300) == 0);
            for (;;) {
                struct inet from = { .port = 0 };
                uint32_t size = sizeof(from);
                long r = type == STREAM ? sc4(LX_accept4, s, 0, 0, 0) : sc6(LX_recvfrom, s, b, 4, 0, &from, &size);
                if (r < 0)
                    break;
                if (type == DGRAM) {   /* all of a flow comes to one and in order, but two flows may be mixed */
                    int i = 0;
                    while (i < FLOWS && port[i] != from.port)
                        i++;
                    CHECK(i < FLOWS && r == 1 && seen[i] < 2 && b[0] == 'a' + seen[i] && (seen[i] == 0 || owner[i] == k));
                    owner[i] = k;
                    got[k] += seen[i]++;
                    continue;
                }
                got[k]++;
                CHECK(take((int)r, b, 2, WAITALL) == 2 && b[0] == 'a' && b[1] == 'b');
                sc1(LX_close, r);
            }
        }
        CHECK(got[0] + got[1] == FLOWS && got[0] >= 5 && got[1] >= 5);
        for (int i = 0; i < FLOWS; i++)
            sc1(LX_close, c[i]);
        sc1(LX_close, one);
        sc1(LX_close, two);
        sc1(LX_close, three);
    }

    /* SO_REUSEADDR: datagram sockets that all ask share; a listener's port is free again while its connections live. */
    struct inet at;
    int u = bound(DGRAM, &at), v = (int)sc3(LX_socket, INET, DGRAM, 0), w = (int)sc3(LX_socket, INET, DGRAM, 0);
    CHECK(set(v, SOL_SOCKET, SO_REUSEADDR, 1) == 0 && sc3(LX_bind, v, &at, sizeof(at)) == -E_ADDRINUSE);
    CHECK(set(u, SOL_SOCKET, SO_REUSEADDR, 1) == 0 && sc3(LX_bind, v, &at, sizeof(at)) == 0);
    CHECK(sc6(LX_sendto, w, "x", 1, 0, &at, sizeof(at)) == 1 && take(v, b, 4, 0) == 1);   /* the last one's */
    sc1(LX_close, u);
    sc1(LX_close, v);
    sc1(LX_close, w);
    uint32_t len = sizeof(at);
    int l = (int)sc3(LX_socket, INET, STREAM, 0), n = (int)sc3(LX_socket, INET, STREAM, 0);
    int c = (int)sc3(LX_socket, INET, STREAM, 0);
    at = (struct inet){ .family = INET, .addr = 0x0100007f };
    CHECK(set(l, SOL_SOCKET, SO_REUSEADDR, 1) == 0 && set(n, SOL_SOCKET, SO_REUSEADDR, 1) == 0);
    CHECK(sc3(LX_bind, l, &at, sizeof(at)) == 0 && sc3(NR_getsockname, l, &at, &len) == 0 && sc2(LX_listen, l, 1) == 0);
    CHECK(sc3(LX_connect, c, &at, sizeof(at)) == 0);
    int a = (int)sc4(LX_accept4, l, 0, 0, 0);
    CHECK(a >= 0 && sc3(LX_bind, n, &at, sizeof(at)) == -E_ADDRINUSE);
    sc1(LX_close, l);
    CHECK(sc3(LX_bind, n, &at, sizeof(at)) == 0 && sc2(LX_listen, n, 1) == 0);
    CHECK(put(c, "old", 3, 0) == 3 && take(a, b, 3, WAITALL) == 3);
    sc1(LX_close, a);
    sc1(LX_close, c);
    sc1(LX_close, n);
}

/* The header, with this TTL and TOS, that raw socket `r` finds: of an ICMP message of `type`, or quoted in it. */
static int arrives(int r, uint8_t type, int quoted, uint8_t ttl, uint8_t tos)
{
    uint8_t b[128];
    for (int i = 0; i < 20; i++) {
        long n = take(r, (char *)b, sizeof(b), 0);
        if (n < 0)
            return 0;
        const uint8_t *h = quoted ? b + 28 : b;
        if (n >= 28 && b[20] == type && (!quoted || n >= 48))
            return h[8] == ttl && h[1] == tos;
    }
    return 0;
}

static void marks(void)
{
    struct inet at, to = { .family = INET, .addr = 0x0100007f };
    int r = (int)sc3(LX_socket, INET, RAW, IPPROTO_ICMP), u = bound(DGRAM, &at), v;
    uint32_t len;
    CHECK(r >= 0 && limit(r, SO_RCVTIMEO, 2000) == 0);
    /* An echo, which the sender gets as well as the system. */
    char echo[8] = { 8, 0, 0, 0, 0x12, 0x34, 0, 1 };
    uint32_t sum = 0x0008 + 0x3412 + 0x0100;
    echo[2] = (char)~sum;
    echo[3] = (char)(~sum >> 8);
    CHECK(set(r, IPPROTO_IP, IP_TTL, 5) == 0 && set(r, IPPROTO_IP, IP_TOS, 0x28) == 0);
    CHECK(sc6(LX_sendto, r, echo, 8, 0, &to, sizeof(to)) == 8 && arrives(r, 8, 0, 5, 0x28));
    /* A datagram to a port nobody has, whose header comes back in the error. */
    struct inet gone;
    sc1(LX_close, bound(DGRAM, &gone));
    CHECK(get(u, IPPROTO_IP, IP_TTL) == 64 && get(u, IPPROTO_IP, IP_TOS) == 0);
    CHECK(sc6(LX_sendto, u, "x", 1, 0, &gone, sizeof(gone)) == 1 && arrives(r, 3, 1, 64, 0));
    CHECK(set(u, IPPROTO_IP, IP_TTL, 1) == 0 && set(u, IPPROTO_IP, IP_TOS, 0x1b8) == 0);
    CHECK(get(u, IPPROTO_IP, IP_TTL) == 1 && get(u, IPPROTO_IP, IP_TOS) == 0xb8);
    CHECK(sc6(LX_sendto, u, "x", 1, 0, &gone, sizeof(gone)) == 1 && arrives(r, 3, 1, 1, 0xb8));
    sc1(LX_close, r);
    CHECK(set(u, IPPROTO_IP, IP_TTL, 0) == -E_INVAL && set(u, IPPROTO_IP, IP_TTL, 256) == -E_INVAL);
    CHECK(set(u, IPPROTO_IP, IP_TTL, 255) == 0 && get(u, IPPROTO_IP, IP_TTL) == 255);
    CHECK(set(u, IPPROTO_IP, IP_TTL, -1) == 0 && get(u, IPPROTO_IP, IP_TTL) == 64);
    /* IPv4's take a byte, and give one. */
    uint8_t one = 9;
    CHECK(sc5(LX_setsockopt, u, IPPROTO_IP, IP_TTL, &one, 1) == 0 && get(u, IPPROTO_IP, IP_TTL) == 9);
    len = 2;
    v = -1;
    CHECK(sc5(LX_getsockopt, u, IPPROTO_IP, IP_TTL, &v, &len) == 0 && len == 1 && v == (int)0xffffff09);
    CHECK(sc5(LX_setsockopt, u, IPPROTO_IP, IP_TTL, &one, 0) == -E_INVAL);
    sc1(LX_close, u);
    /* A connection's congestion bits stay TCP's; and one that is accepted takes after its listener. */
    int l = bound(STREAM, &at), c = (int)sc3(LX_socket, INET, STREAM, 0);
    CHECK(set(l, IPPROTO_IP, IP_TOS, 0x13) == 0 && get(l, IPPROTO_IP, IP_TOS) == 0x10 && set(l, IPPROTO_IP, IP_TTL, 33) == 0);
    CHECK(sc2(LX_listen, l, 1) == 0 && sc3(LX_connect, c, &at, sizeof(at)) == 0);
    int s = (int)sc4(LX_accept4, l, 0, 0, 0);
    CHECK(s >= 0 && get(s, IPPROTO_IP, IP_TTL) == 33 && get(s, IPPROTO_IP, IP_TOS) == 0x10);
    CHECK(get(c, IPPROTO_IP, IP_TTL) == 64 && set(c, IPPROTO_IPV6, HOPS, 9) != 0);
    sc1(LX_close, l);
    sc1(LX_close, c);
    sc1(LX_close, s);
    int six = (int)sc3(LX_socket, INET6, DGRAM, 0);
    if (six < 0)                                                       /* a Linux without IPv6 */
        return;
    CHECK(get(six, IPPROTO_IPV6, HOPS) == 64 && get(six, IPPROTO_IPV6, TCLASS) == 0);
    CHECK(set(six, IPPROTO_IPV6, HOPS, 0) == 0 && get(six, IPPROTO_IPV6, HOPS) == 0);
    CHECK(set(six, IPPROTO_IPV6, HOPS, 256) == -E_INVAL && set(six, IPPROTO_IPV6, HOPS, -1) == 0);
    CHECK(get(six, IPPROTO_IPV6, HOPS) == 64 && set(six, IPPROTO_IPV6, TCLASS, 0xb8) == 0);
    CHECK(get(six, IPPROTO_IPV6, TCLASS) == 0xb8 && set(six, IPPROTO_IPV6, TCLASS, 256) == -E_INVAL);
    CHECK(set(six, IPPROTO_IPV6, TCLASS, -1) == 0 && get(six, IPPROTO_IPV6, TCLASS) == 0);
    CHECK(set(six, IPPROTO_IP, IP_TTL, 7) == 0 && get(six, IPPROTO_IP, IP_TTL) == 7);
    sc1(LX_close, six);
}

/* net.ipv4.ping_group_range, set; what the write answers. */
static long groups(const char *say)
{
    long fd = sc4(LX_openat, -100, "/proc/sys/net/ipv4/ping_group_range", 1, 0), n = 0;
    while (say[n])
        n++;
    long rc = fd < 0 ? fd : sc3(LX_write, fd, say, n);
    if (fd >= 0)
        sc1(LX_close, fd);
    return rc;
}

static uint16_t port_of(int s)
{
    struct inet at = { 0 };
    uint32_t len = sizeof(at);
    CHECK(sc3(NR_getsockname, s, &at, &len) == 0);
    return at.port;
}

/* One echo from `s` to `to`, and its answer: the socket's own identifier, whatever the message had, and the rest as sent. */
static int echoed(int s, const void *to, uint32_t tolen, uint8_t ask, uint8_t answer, uint8_t tag)
{
    uint8_t out[12] = { ask, 0, 0x55, 0x55, 0xde, 0xad, 0, tag, 'p', 'i', 'n', tag }, in[32];
    uint16_t port = port_of(s);
    if (sc6(LX_sendto, s, out, 12, 0, to, tolen) != 12 || take(s, (char *)in, sizeof(in), 0) != 12)
        return 0;
    return in[0] == answer && in[1] == 0 && same((char *)in + 4, (char *)&port, 2) && same((char *)in + 6, (char *)out + 6, 6);
}

static void pings(void)
{
    struct inet lo = { .family = INET, .addr = 0x0100007f }, own = lo;
    char was[32] = { 0 }, now[32] = { 0 }, b[32];
    long fd = sc4(LX_openat, -100, "/proc/sys/net/ipv4/ping_group_range", 0, 0);
    CHECK(fd >= 0 && sc3(LX_read, fd, was, 31) > 3);
    sc1(LX_close, fd);
    /* Nobody at all, root neither. */
    CHECK(groups("1 0\n") == 4 && sc3(LX_socket, INET, DGRAM, IPPROTO_ICMP) == -E_ACCES);
    CHECK(groups("7") == -E_INVAL && groups("a b") == -E_INVAL && groups("0 99999999999") == -E_INVAL);
    CHECK(groups("0\t5\n") == 4);
    fd = sc4(LX_openat, -100, "/proc/sys/net/ipv4/ping_group_range", 0, 0);
    CHECK(sc3(LX_read, fd, now, 31) == 4 && same(now, "0\t5\n", 4));
    sc1(LX_close, fd);
    int s = (int)sc3(LX_socket, INET, DGRAM, IPPROTO_ICMP), o = (int)sc3(LX_socket, INET, DGRAM, IPPROTO_ICMP), kind = 0;
    uint32_t len = 4;
    CHECK(s >= 0 && o >= 0 && limit(s, SO_RCVTIMEO, 2000) == 0 && limit(o, SO_RCVTIMEO, 50) == 0);
    CHECK(sc5(LX_getsockopt, s, SOL_SOCKET, 3 /* SO_TYPE */, &kind, &len) == 0 && kind == DGRAM);
    /* An identifier that is asked for, and one that is taken. */
    own.port = 0x3412;
    CHECK(sc3(LX_bind, s, &own, sizeof(own)) == 0 && port_of(s) == 0x3412);
    CHECK(sc3(LX_bind, o, &own, sizeof(own)) == -E_ADDRINUSE);
    CHECK(echoed(s, &lo, sizeof(lo), 8, 0, 1) && echoed(s, &lo, sizeof(lo), 8, 0, 2));
    CHECK(take(o, b, sizeof(b), 0) == -E_AGAIN);                       /* not the other's */
    CHECK(sc3(LX_connect, s, &lo, sizeof(lo)) == 0 && echoed(s, 0, 0, 8, 0, 3));
    /* Nothing but an echo request, and a whole one. */
    char odd[8] = { 13 }, reply[8] = { 0 }, code[8] = { 8, 1 }, small[4] = { 8 };
    CHECK(put(s, odd, 8, 0) == -E_INVAL && put(s, reply, 8, 0) == -E_INVAL);
    CHECK(put(s, code, 8, 0) == -E_INVAL && put(s, small, 4, 0) == -E_INVAL);
    sc1(LX_close, s);
    sc1(LX_close, o);
    struct inet6 lo6 = { .family = INET6, .addr = { [15] = 1 } };
    int six = (int)sc3(LX_socket, INET6, DGRAM, 58);
    if (six != -97) {
        CHECK(six >= 0 && limit(six, SO_RCVTIMEO, 2000) == 0);
        CHECK(sc3(LX_connect, six, &lo6, sizeof(lo6)) == 0 && echoed(six, &lo6, sizeof(lo6), 128, 129, 4));
        sc1(LX_close, six);
    }
    CHECK(groups(was) > 0);
}

/* `n` datagrams of a byte that all have room: each comes, however late the kernel gets to it. */
static void all(int p[2], int n)
{
    char b;
    CHECK(limit(p[1], SO_RCVTIMEO, 10000) == 0);
    for (int i = 0; i < n; i++)
        CHECK(put(p[0], "x", 1, 0) == 1);
    for (int i = 0; i < n; i++)
        CHECK(take(p[1], &b, 1, 0) == 1);
}

/* Of `n` datagrams at least `least` have room, and fewer than `most`. The kernel may still be at them when the last send
 * is back, on another CPU, and what it brings while the others are taken has room again; so it gets more time with each
 * try, and one try that finds what fits is enough: a queue without the limit has them all, however long it takes. */
static void some(int p[2], int n, int least, int most)
{
    char b;
    CHECK(limit(p[1], SO_RCVTIMEO, 100) == 0);
    for (int try = 1;; try++) {
        int got = 0;
        for (int i = 0; i < n; i++)
            CHECK(put(p[0], "x", 1, 0) == 1);
        pause_ms(20 * try);
        while (take(p[1], &b, 1, 0) == 1)
            got++;
        int fits = got >= least && got < most;
        if (fits || try == 20) {
            CHECK(fits);
            return;
        }
    }
}

static void queue(void)
{
    int p[2];
    couple(2, p);
    all(p, 80);
    CHECK(set(p[1], SOL_SOCKET, SO_RCVBUF, 5000) == 0 && get(p[1], SOL_SOCKET, SO_RCVBUF) == 10000);
    some(p, 80, 2, 30);
    CHECK(set(p[1], SOL_SOCKET, SO_RCVBUF, 0) == 0 && get(p[1], SOL_SOCKET, SO_RCVBUF) == 2304);
    some(p, 9, 1, 10);                                                 /* one always fits */
    CHECK(set(p[1], SOL_SOCKET, SO_RCVBUF, 1 << 30) == 0 && get(p[1], SOL_SOCKET, SO_RCVBUF) >= 212992);
    all(p, 150);
    CHECK(set(p[0], SOL_SOCKET, SO_SNDBUF, 20000) == 0 && get(p[0], SOL_SOCKET, SO_SNDBUF) == 40000);
    CHECK(set(p[0], SOL_SOCKET, SO_SNDBUF, 1) == 0 && get(p[0], SOL_SOCKET, SO_SNDBUF) == 4608);
    uncouple(p);
}

/* Room for descriptors, and a receive that brings none: the room is no number of them. */
static void room(void)
{
    static const int types[] = { STREAM, DGRAM, 5 /* SOCK_SEQPACKET */ }, flags[] = { OOB, ERRQUEUE, 0 };
    for (int t = 0; t < 3; t++)
        for (int f = 0; f < 3; f++) {
            int p[2], alone = (int)sc3(LX_socket, UNIX, types[t], 0);
            char b[4];
            uint64_t control[16] = { 0 };
            struct vec v = { b, 4 };
            struct msg m = { .iov = &v, .iovlen = 1, .control = control, .controllen = sizeof(control) };
            CHECK(alone >= 0 && sc4(NR_socketpair, UNIX, types[t], 0, p) == 0);
            CHECK(sc3(LX_recvmsg, p[0], &m, flags[f] | DONTWAIT) < 0 && sc3(LX_recvmsg, alone, &m, flags[f] | DONTWAIT) < 0);
            CHECK(control[0] == 0);
            sc1(LX_close, alone);
            uncouple(p);
        }
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxmsg", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("peek", peek);
    part("wait", wait);
    part("trunc", trunc);
    part("limits", limits);
    part("many", many);
    part("close", closes);
    long six = sc3(LX_socket, INET6, STREAM, 0);
    sc1(LX_close, six);
    if (six == -97)                                                    /* a Linux without IPv6 */
        lx_puts("lxmsg: both not asked: no IPv6 here\n");
    else
        part("both", both);
    part("share", share);
    part("marks", marks);
    part("pings", pings);
    part("queue", queue);
    part("room", room);
    lx_puts(g_failed ? "lxmsg: FAIL\n" : "lxmsg: ok\n");
    return g_failed;
}
