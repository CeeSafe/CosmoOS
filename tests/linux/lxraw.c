/*
 * lxraw.c - Raw ICMP and ICMPv6 sockets, what ping and traceroute open:
 * raw(7), icmp(7), ipv6(7) and RFC 3542 (docs/compat/linux/testing.md). All of
 * it on the loopback interface, as the superuser. Freestanding, and passes on
 * Linux too, where the parts about IPv6 are left out if that kernel has none.
 *   echo     a request over 127.0.0.1, and its answer, each with its header
 *   echo6    the same over ::1: no header, and the checksum filled in
 *   filter   the types a socket does not want, of both families
 *   names    bound and connected: whose messages come, and where one goes
 *   group    IP_MULTICAST_IF, which ping -I sets before it binds
 *   closed   a datagram to a port nobody has: what traceroute waits for
 *   refused  addresses that are not this machine's, odd places for a
 *            checksum, and a user who is not the superuser
 */

#include "lxabi.h"

enum { INET = 2, INET6 = 10, DGRAM = 2, RAW = 3, CLOEXEC = 02000000 };
enum { ICMP = 1, ICMPV6 = 58, SOL_RAW_ = 255, FILTER = 1, CHECKSUM = 7 };
enum { ECHO_REPLY = 0, UNREACHABLE = 3, ECHO = 8, UNREACHABLE6 = 1, ECHO6 = 128, ECHO_REPLY6 = 129 };
enum { M_DONTWAIT = 0x40, IN = 1 };
enum { E_PERM = 1, E_AGAIN = 11, E_INVAL = 22, E_NOPROTOOPT = 92, E_AFNOSUPPORT = 97, E_ADDRNOTAVAIL = 99, E_NOTCONN = 107 };

struct name { uint16_t family, port; uint32_t word[6]; };       /* a sockaddr_in or a sockaddr_in6 */
struct pfd { int32_t fd; int16_t events, revents; };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxraw: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static struct name at4(int last)
{
    struct name n = { INET, 0, { 0x7fu | (uint32_t)last << 24 } };   /* 127.0.0.`last` */
    return n;
}
static struct name at6(void)
{
    struct name n = { INET6, 0, { 0, 0, 0, 0, 0x01000000u } };       /* ::1 */
    return n;
}
#define SIZE(n) ((n)->family == INET ? 16 : 28)

static unsigned char g_got[256];
static struct name g_from;

/* The next message within a second, or an error. */
static long next(int s)
{
    struct pfd p = { s, IN, 0 };
    int64_t second[2] = { 1, 0 };
    int len = sizeof(g_from);
    if (sc5(LX_ppoll, &p, 1, second, 0, 8) != 1)
        return -E_AGAIN;
    return sc6(LX_recvfrom, s, g_got, sizeof(g_got), M_DONTWAIT, &g_from, &len);
}

/* An echo request `seq` of 16 bytes to `to`, or to nobody if that is null. A wrong checksum for ICMPv6, on purpose. */
static long ask(int s, int family, int seq, const struct name *to)
{
    unsigned char m[16] = { family == INET ? ECHO : ECHO6, 0, 0xde, 0xad, 0x4c, 0x58, 0, (unsigned char)seq, 'h', 'e', 'l', 'l', 'o' };
    if (family == INET) {
        uint32_t sum = 0;
        m[2] = m[3] = 0;
        for (int i = 0; i < 16; i += 2)
            sum += (uint32_t)m[i] << 8 | m[i + 1];
        sum = (sum & 0xffff) + (sum >> 16);
        sum = ~(sum + (sum >> 16)) & 0xffff;
        m[2] = (unsigned char)(sum >> 8);
        m[3] = (unsigned char)sum;
    }
    return sc6(LX_sendto, s, m, sizeof(m), 0, to, to ? SIZE(to) : 0);
}

/* Whether g_got is echo message `type` `seq` of ask's, `at` bytes in. */
static int echoed(int at, int type, int seq)
{
    const unsigned char *m = g_got + at;
    return m[0] == type && m[1] == 0 && m[4] == 0x4c && m[5] == 0x58 && m[6] == 0 && m[7] == seq && m[8] == 'h' && m[12] == 'o';
}

static int opened(int family)
{
    int s = (int)sc3(LX_socket, family, RAW | CLOEXEC, family == INET ? ICMP : ICMPV6);
    CHECK(s >= 0);
    return s;
}

static void echo(void)
{
    struct name lo = at4(1);
    int s = opened(INET);
    CHECK(ask(s, INET, 1, &lo) == 16);
    /* Both pass by here, the request too, each behind an IPv4 header. */
    CHECK(next(s) == 36 && g_got[0] == 0x45 && g_got[9] == ICMP && echoed(20, ECHO, 1));
    CHECK(next(s) == 36 && g_got[0] == 0x45 && g_got[9] == ICMP && echoed(20, ECHO_REPLY, 1));
    CHECK(g_from.family == INET && g_from.port == 0 && g_from.word[0] == lo.word[0] && g_got[12] == 127 && g_got[19] == 1);
    sc1(LX_close, s);
}

static void echo6(void)
{
    struct name lo = at6();
    int s = opened(INET6);
    CHECK(ask(s, INET6, 2, &lo) == 16);
    CHECK(next(s) == 16 && echoed(0, ECHO6, 2) && (g_got[2] != 0xde || g_got[3] != 0xad));
    CHECK(next(s) == 16 && echoed(0, ECHO_REPLY6, 2));   /* answered: the checksum was right */
    CHECK(g_from.family == INET6 && g_from.word[4] == lo.word[4] && g_from.word[1] == 0);
    sc1(LX_close, s);
}

static void filter(int six)
{
    struct name lo = at4(1), lo6 = at6();
    int s = opened(INET), len = 4;
    uint32_t f = 1u << ECHO, got = 7;
    CHECK(sc5(LX_getsockopt, s, SOL_RAW_, FILTER, &got, &len) == 0 && got == 0 && len == 4);
    CHECK(sc5(LX_setsockopt, s, SOL_RAW_, FILTER, &f, 4) == 0);
    CHECK(sc5(LX_getsockopt, s, SOL_RAW_, FILTER, &got, &len) == 0 && got == f && len == 4);
    CHECK(ask(s, INET, 3, &lo) == 16);
    CHECK(next(s) == 36 && echoed(20, ECHO_REPLY, 3));   /* the answer first: the request was not wanted */
    sc1(LX_close, s);
    s = (int)sc3(LX_socket, INET, DGRAM | CLOEXEC, 0);
    CHECK(sc5(LX_setsockopt, s, SOL_RAW_, FILTER, &f, 4) == -E_NOPROTOOPT);
    sc1(LX_close, s);
    if (!six)
        return;
    /* All blocked but the answers, as ping6 asks. */
    uint32_t w[8], back[8] = { 0 };
    for (int i = 0; i < 8; i++)
        w[i] = 0xffffffffu;
    w[ECHO_REPLY6 / 32] &= ~(1u << ECHO_REPLY6 % 32);
    s = opened(INET6);
    CHECK(sc5(LX_setsockopt, s, ICMPV6, FILTER, w, 32) == 0);
    len = 32;
    CHECK(sc5(LX_getsockopt, s, ICMPV6, FILTER, back, &len) == 0 && len == 32 && back[0] == w[0] && back[4] == w[4] && back[7] == w[7]);
    CHECK(ask(s, INET6, 4, &lo6) == 16);
    CHECK(next(s) == 16 && echoed(0, ECHO_REPLY6, 4));
    sc1(LX_close, s);
}

static void names(void)
{
    struct name one = at4(1), two = at4(2), n;
    int len = sizeof(n);
    int s = opened(INET), all = opened(INET);
    CHECK(sc3(LX_getsockname, s, &n, &len) == 0 && n.family == INET && n.word[0] == 0);
    CHECK(sc3(LX_getpeername, s, &n, &len) == -E_NOTCONN);
    CHECK(sc3(LX_bind, s, &two, 16) == 0);
    len = sizeof(n);
    CHECK(sc3(LX_getsockname, s, &n, &len) == 0 && n.word[0] == two.word[0]);
    /* A request to 127.0.0.1 from 127.0.0.2: the answer is to the address that is bound, the request is not. */
    CHECK(ask(s, INET, 5, &one) == 16);
    CHECK(next(s) == 36 && echoed(20, ECHO_REPLY, 5) && g_got[15] == 1 && g_got[19] == 2);
    CHECK(next(all) == 36 && echoed(20, ECHO, 5) && g_got[15] == 2 && next(all) == 36);
    /* Connected: a message that names nobody goes there, and only what comes from there is read. */
    CHECK(sc3(LX_connect, s, &one, 16) == 0);
    CHECK(ask(s, INET, 6, 0) == 16 && next(s) == 36 && echoed(20, ECHO_REPLY, 6));
    CHECK(ask(s, INET, 7, &two) == 16);   /* from 127.0.0.2 to itself: both are from another */
    CHECK(next(all) == 36 && next(all) == 36);   /* number 6's */
    CHECK(next(all) == 36 && echoed(20, ECHO, 7) && next(all) == 36 && echoed(20, ECHO_REPLY, 7));
    CHECK(sc6(LX_recvfrom, s, g_got, sizeof(g_got), M_DONTWAIT, 0, 0) == -E_AGAIN);
    sc1(LX_close, s);
    sc1(LX_close, all);
}

static void closed(int six)
{
    /* A UDP port that was just given up. */
    for (int family = INET; family == INET || (six && family == INET6); family += INET6 - INET) {
        struct name to = family == INET ? at4(1) : at6(), n;
        int len = sizeof(n);
        int r = opened(family), u = (int)sc3(LX_socket, family, DGRAM | CLOEXEC, 0);
        CHECK(sc3(LX_bind, u, &to, SIZE(&to)) == 0 && sc3(LX_getsockname, u, &n, &len) == 0);
        sc1(LX_close, u);
        u = (int)sc3(LX_socket, family, DGRAM | CLOEXEC, 0);
        CHECK(sc6(LX_sendto, u, "probe", 5, 0, &n, SIZE(&n)) == 5);
        long got = next(r);
        int at = family == INET ? 20 : 0, quoted = at + 8 + (family == INET ? 20 : 40);
        CHECK(got >= quoted + 8 && g_got[at] == (family == INET ? UNREACHABLE : UNREACHABLE6) &&
              g_got[at + 1] == (family == INET ? 3 : 4));
        CHECK(g_got[quoted + 2] == (n.port & 0xff) && g_got[quoted + 3] == n.port >> 8);   /* whose datagram it was */
        sc1(LX_close, u);
        sc1(LX_close, r);
    }
}

/* As an address, as a struct ip_mreq, and as BusyBox's ping gives it: a sockaddr_in, which has its address where a
 * struct ip_mreqn has it. */
static void group(void)
{
    enum { MULTICAST_IF = 32 };
    uint32_t mine[4] = { 0, 0x0900007fu, 0, 0 }, far[4] = { 0, 0x010200c0u, 0, 0 }, v = 1, len = 4;
    int s = opened(INET);
    CHECK(sc5(LX_getsockopt, s, 0, MULTICAST_IF, &v, &len) == 0 && len == 4 && v == 0);
    for (int size = 8; size <= 16; size += 4) {
        CHECK(sc5(LX_setsockopt, s, 0, MULTICAST_IF, mine, size) == 0);
        CHECK(sc5(LX_getsockopt, s, 0, MULTICAST_IF, &v, &len) == 0 && v == mine[1]);
        CHECK(sc5(LX_setsockopt, s, 0, MULTICAST_IF, far, size) == -E_ADDRNOTAVAIL);
    }
    CHECK(sc5(LX_setsockopt, s, 0, MULTICAST_IF, &far[1], 4) == -E_ADDRNOTAVAIL);
    CHECK(sc5(LX_setsockopt, s, 0, MULTICAST_IF, &mine[1], 3) == -E_INVAL);
    CHECK(sc5(LX_setsockopt, s, 0, MULTICAST_IF, &mine[2], 4) == 0);
    CHECK(sc5(LX_getsockopt, s, 0, MULTICAST_IF, &v, &len) == 0 && v == 0);
    sc1(LX_close, s);
}

static void refused(int six)
{
    struct name far = { INET, 0, { 0x010200c0u } };   /* 192.0.2.1 */
    int s = opened(INET), two = 2, three = 3;
    CHECK(sc3(LX_bind, s, &far, 16) == -E_ADDRNOTAVAIL);
    sc1(LX_close, s);
    if (six) {
        s = opened(INET6);
        CHECK(sc5(LX_setsockopt, s, SOL_RAW_, CHECKSUM, &two, 4) == 0);
        CHECK(sc5(LX_setsockopt, s, SOL_RAW_, CHECKSUM, &three, 4) == -E_INVAL);
        CHECK(sc5(LX_setsockopt, s, 41, 26 /* IPV6_V6ONLY */, &two, 4) == -E_INVAL);
        sc1(LX_close, s);
    }
    long pid = sc5(LX_clone, 17 /* SIGCHLD */, 0, 0, 0, 0);
    if (pid == 0) {
        int ok = sc3(LX_setresuid, 1000, 1000, 1000) == 0;
        ok = ok && sc3(LX_socket, INET, RAW, ICMP) == -E_PERM;
        ok = ok && (!six || sc3(LX_socket, INET6, RAW, ICMPV6) == -E_PERM);
        sc1(LX_exit_group, ok ? 0 : 1);
    }
    int st = -1;
    CHECK(sc4(LX_wait4, pid, &st, 0, 0) == pid && st == 0);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int probe = (int)sc3(LX_socket, INET6, RAW, ICMPV6);
    int six = probe >= 0;
    if (six)
        sc1(LX_close, probe);
#define PART(name, call) do { int before = g_failed; g_failed = 0; call; if (!g_failed) lx_part_ok("lxraw", name); g_failed |= before; } while (0)
    PART("echo", echo());
    if (six)
        PART("echo6", echo6());
    PART("filter", filter(six));
    PART("names", names());
    PART("group", group());
    PART("closed", closed(six));
    PART("refused", refused(six));
    lx_puts(g_failed ? "lxraw: FAIL\n" : "lxraw: ok\n");
    return g_failed;
}
