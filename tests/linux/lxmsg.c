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

enum { UNIX = 1, INET = 2, STREAM = 1, DGRAM = 2, SOL_SOCKET = 1, SO_BROADCAST = 6, SO_LINGER = 13, SO_RCVTIMEO = 20,
       SO_SNDTIMEO = 21 };
enum { OOB = 1, PEEK = 2, TRUNC = 0x20, DONTWAIT = 0x40, WAITALL = 0x100, ERRQUEUE = 0x2000, WAITFORONE = 0x10000 };
enum { E_AGAIN = 11, E_ACCES = 13, E_FAULT = 14, E_INVAL = 22, E_DOM = 33, E_OPNOTSUPP = 95, E_CONNRESET = 104 };

struct inet { uint16_t family, port; uint32_t addr; uint8_t zero[8]; };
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
    char b[8] = "........";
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
    lx_puts(g_failed ? "lxmsg: FAIL\n" : "lxmsg: ok\n");
    return g_failed;
}
