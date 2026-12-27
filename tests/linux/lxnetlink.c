/*
 * lxnetlink.c - Netlink as programs use it to learn of the network's
 * interfaces, addresses and routes, and to change them (netlink(7),
 * rtnetlink(7); docs/compat/linux/testing.md). Freestanding, and passes on
 * Linux too, in a network of its own there (unshare), where it brings the
 * loopback interface up first.
 *   ports    a number for each socket, given or chosen
 *   links    every interface, one by name, one there is not
 *   addrs    127.0.0.1 is lo's; the shortest question there is (musl's)
 *   routes   where a packet to oneself goes
 *   reads    a datagram's length before it is read; nothing yet; poll
 *   refused  what no one has, what is not a request's, what one may not do
 *   news     a listener hears of a change, and only of its groups'
 */

#include "lxabi.h"

#ifdef __x86_64__
#define UNSHARE 272
#else
#define UNSHARE 97
#endif

enum { NETLINK = 16, RAW = 3, DGRAM = 2, CHLD = 17, E_PERM = 1, E_AGAIN = 11, E_NODEV = 19, E_ADDRINUSE = 98,
       E_OPNOTSUPP = 95, E_PROTONOSUPPORT = 93, NEWNET = 0x40000000, NEWUSER = 0x10000000 };
enum { REQUEST = 1, MULTI = 2, ACK = 4, DUMP = 0x300, ERROR = 2, DONE = 3,
       NEWLINK = 16, GETLINK = 18, NEWADDR = 20, GETADDR = 22, NEWROUTE = 24, GETROUTE = 26, SETLINK = 19 };
enum { PEEK = 2, TRUNC = 0x20, DONTWAIT = 0x40 };

struct sockaddr_nl { uint16_t family, pad; uint32_t port, groups; };
struct nlmsghdr { uint32_t len; uint16_t type, flags; uint32_t seq, port; };
struct ifinfomsg { uint8_t family, pad; uint16_t type; int32_t index; uint32_t flags, change; };
struct ifaddrmsg { uint8_t family, prefix, flags, scope; uint32_t index; };
struct rtmsg { uint8_t family, dst_len, src_len, tos, table, protocol, scope, type; uint32_t flags; };

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxnetlink: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static union { char b[8192]; uint32_t align; } g_in, g_out;
static uint32_t g_seq;
static int g_lo;
static uint32_t g_mtu;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static int opened(uint32_t groups)
{
    struct sockaddr_nl a = { NETLINK, 0, 0, groups };
    int s = (int)sc3(LX_socket, NETLINK, RAW | 02000000, 0);
    CHECK(s >= 0 && sc3(LX_bind, s, &a, sizeof(a)) == 0);
    return s;
}

/* A request: its header, `n` bytes of its own and what attr() adds after. */
static struct nlmsghdr *asked(int type, int flags, const void *body, uint32_t n)
{
    struct nlmsghdr *h = (void *)g_out.b;
    for (uint32_t i = 0; i < 512; i++)
        g_out.b[i] = 0;
    *h = (struct nlmsghdr){ 16 + n, (uint16_t)type, (uint16_t)(REQUEST | flags), ++g_seq, 0 };
    for (uint32_t i = 0; i < n; i++)
        g_out.b[16 + i] = ((const char *)body)[i];
    return h;
}

static void attr(int type, const void *v, uint32_t n)
{
    struct nlmsghdr *h = (void *)g_out.b;
    uint32_t at = (h->len + 3) & ~3u;
    *(uint16_t *)(void *)(g_out.b + at) = (uint16_t)(4 + n);
    *(uint16_t *)(void *)(g_out.b + at + 2) = (uint16_t)type;
    for (uint32_t i = 0; i < n; i++)
        g_out.b[at + 4 + i] = ((const char *)v)[i];
    h->len = at + 4 + n;
}

static long sent(int s) { return sc6(LX_sendto, s, g_out.b, ((struct nlmsghdr *)(void *)g_out.b)->len, 0, 0, 0); }

/* The attribute `type` of a message whose own fields are `fixed` bytes, or null. */
static const char *has(const struct nlmsghdr *h, uint32_t fixed, int type, uint32_t *n)
{
    const char *p = (const char *)h, *end = p + h->len;
    for (p += 16 + fixed; p + 4 <= end; p += (*(const uint16_t *)(const void *)p + 3) & ~3u) {
        if (*(const uint16_t *)(const void *)p < 4)
            return 0;
        if ((*(const uint16_t *)(const void *)(p + 2) & 0x3fff) == type) {
            *n = *(const uint16_t *)(const void *)p - 4u;
            return p + 4;
        }
    }
    return 0;
}

/* One datagram's messages, one a call; `left` is the caller's, 0 at first. A
 * new datagram is read when one is over. */
static struct nlmsghdr *next(int s, char **at, long *left)
{
    if (*left < 16) {
        struct sockaddr_nl from = { 0, 0, 77, 0 };
        uint32_t size = sizeof(from);
        *left = sc6(LX_recvfrom, s, g_in.b, sizeof(g_in.b), 0, &from, &size);
        *at = g_in.b;
        CHECK(*left >= 16 && size == 12 && from.family == NETLINK && from.port == 0);
        if (*left < 16)
            return 0;
    }
    struct nlmsghdr *h = (void *)*at;
    CHECK(h->len >= 16 && (long)h->len <= *left);
    long step = (h->len + 3) & ~3u;
    *at += step;
    *left -= step;
    return h;
}

/* The errno an acknowledgement carries (0: done), or 1 if what came is none. */
static int answer(int s)
{
    char *at = 0;
    long left = 0;
    struct nlmsghdr *h = next(s, &at, &left);
    if (h == 0 || h->type != ERROR)
        return 1;
    const struct nlmsghdr *about = (const void *)((const char *)h + 20);
    CHECK(h->seq == g_seq && about->seq == g_seq && about->type == ((struct nlmsghdr *)(void *)g_out.b)->type);
    return *(int *)(void *)((char *)h + 16);
}

static void part(const char *name, int before)
{
    if (!g_failed)
        lx_part_ok("lxnetlink", name);
    g_failed |= before;
}

static void ports(void)
{
    struct sockaddr_nl a, b, want = { NETLINK, 0, 0, 0 };
    uint32_t n = sizeof(a);
    int s = opened(0), t = opened(0), u = (int)sc3(LX_socket, NETLINK, DGRAM, 0);
    CHECK(sc3(LX_getsockname, s, &a, &n) == 0 && n == 12 && a.family == NETLINK && a.port != 0 && a.groups == 0);
    CHECK(sc3(LX_getsockname, t, &b, &n) == 0 && b.port != 0 && b.port != a.port);
    want.port = a.port;
    CHECK(sc3(LX_bind, u, &want, sizeof(want)) == -E_ADDRINUSE);
    want.port = 0x7ffffff0;
    CHECK(sc3(LX_bind, u, &want, sizeof(want)) == 0 && sc3(LX_getsockname, u, &b, &n) == 0 && b.port == 0x7ffffff0);
    CHECK(sc3(LX_bind, u, &want, 8) == -22);
    CHECK(sc3(LX_socket, NETLINK, 1, 0) == -94);   /* a stream of messages there is not */
    sc1(LX_close, s);
    sc1(LX_close, t);
    sc1(LX_close, u);
}

static void links(void)
{
    static const struct ifinfomsg all;
    int s = opened(0), seen = 0, n = 0, done = 0;
    uint32_t len;
    char *at = 0;
    long left = 0;
    struct nlmsghdr *h;
    asked(GETLINK, DUMP, &all, sizeof(all));
    CHECK(sent(s) == 32);
    while (!done && (h = next(s, &at, &left)) != 0) {
        CHECK((h->flags & MULTI) && h->seq == g_seq && h->port != 0);
        if (h->type == DONE) {
            done = 1;
            CHECK(left <= 0 && *(int *)(void *)((char *)h + 16) == 0);
            continue;
        }
        const struct ifinfomsg *i = (const void *)((char *)h + 16);
        const char *name = has(h, 16, 3, &len), *mtu = has(h, 16, 4, &len), *mac = has(h, 16, 1, &len);
        CHECK(h->type == NEWLINK && i->index > 0 && name != 0 && mtu != 0 && mac != 0 && len == 6);
        n++;
        if (name != 0 && mtu != 0 && same(name, "lo")) {
            seen++;
            g_lo = i->index;
            g_mtu = *(const uint32_t *)(const void *)mtu;
            CHECK(i->type == 772 && (i->flags & 0x49) == 0x49);   /* up, loopback, running */
        }
    }
    CHECK(done && seen == 1 && n >= 1);

    /* The one named lo, alone and not as a part of many. */
    struct ifinfomsg one = { 0 };
    asked(GETLINK, 0, &one, sizeof(one));
    attr(3, "lo", 3);
    CHECK(sent(s) > 0);
    left = 0;
    h = next(s, &at, &left);
    CHECK(h != 0 && h->type == NEWLINK && !(h->flags & MULTI));
    CHECK(h != 0 && ((const struct ifinfomsg *)(const void *)((char *)h + 16))->index == g_lo);
    one.index = 9999;
    asked(GETLINK, 0, &one, sizeof(one));
    CHECK(sent(s) > 0 && answer(s) == -E_NODEV);
    sc1(LX_close, s);
}

static void addrs(void)
{
    int s = opened(0), seen = 0, done = 0;
    uint32_t len;
    char *at = 0, family = 2;
    long left = 0;
    struct nlmsghdr *h;
    asked(GETADDR, DUMP, &family, 1);   /* a header and one byte */
    CHECK(sent(s) == 17);
    while (!done && (h = next(s, &at, &left)) != 0) {
        if (h->type == DONE) {
            done = 1;
            continue;
        }
        const struct ifaddrmsg *a = (const void *)((char *)h + 16);
        const char *local = has(h, 8, 2, &len);
        CHECK(h->type == NEWADDR && a->family == 2 && local != 0 && len == 4);
        if (local != 0 && local[0] == 127 && local[1] == 0 && local[2] == 0 && local[3] == 1) {
            const char *label = has(h, 8, 3, &len);
            CHECK((int)a->index == g_lo && a->prefix == 8 && a->scope == 254 && label != 0 && same(label, "lo"));
            seen++;
        }
    }
    CHECK(done && seen == 1);
    sc1(LX_close, s);
}

static void routes(void)
{
    static const unsigned char me[4] = { 127, 0, 0, 1 };
    int s = opened(0), done = 0;
    uint32_t len;
    char *at = 0;
    long left = 0;
    struct nlmsghdr *h;
    struct rtmsg r = { .family = 2 };
    asked(GETROUTE, DUMP, &r, sizeof(r));
    CHECK(sent(s) > 0);
    while (!done && (h = next(s, &at, &left)) != 0) {
        const struct rtmsg *m = (const void *)((char *)h + 16);
        done = h->type == DONE;
        CHECK(done || (h->type == NEWROUTE && m->family == 2 && has(h, 12, 4, &len) != 0));
    }
    CHECK(done);
    r.dst_len = 32;
    asked(GETROUTE, 0, &r, sizeof(r));
    attr(1, me, 4);
    CHECK(sent(s) > 0);
    left = 0;
    h = next(s, &at, &left);
    CHECK(h != 0 && h->type == NEWROUTE && ((const struct rtmsg *)(const void *)((char *)h + 16))->type == 2);
    const char *dev = h ? has(h, 12, 4, &len) : 0;
    CHECK(dev != 0 && *(const int *)(const void *)dev == g_lo);
    sc1(LX_close, s);
}

static void reads(void)
{
    static const struct ifinfomsg all;
    int s = opened(0);
    struct { int fd; short events, revents; } p = { s, 1, 0 };
    long now[2] = { 0, 0 };
    CHECK(sc4(LX_recvfrom, s, g_in.b, 4096, DONTWAIT) == -E_AGAIN);
    CHECK(sc5(LX_ppoll, &p, 1, now, 0, 0) == 0);
    asked(GETLINK, DUMP, &all, sizeof(all));
    CHECK(sent(s) > 0);
    CHECK(sc5(LX_ppoll, &p, 1, now, 0, 0) == 1 && p.revents == 1);
    long whole = sc6(LX_recvfrom, s, g_in.b, 16, PEEK | TRUNC, 0, 0);
    CHECK(whole > 16 && sc6(LX_recvfrom, s, g_in.b, 16, PEEK, 0, 0) == 16);
    CHECK(sc6(LX_recvfrom, s, g_in.b, sizeof(g_in.b), 0, 0, 0) == whole);
    sc1(LX_close, s);
}

static void refused(void)
{
    struct ifinfomsg up = { .index = g_lo, .flags = 1, .change = 1 };
    int s = opened(0);
    asked(200, 0, &up, sizeof(up));
    CHECK(sent(s) > 0 && answer(s) == -E_OPNOTSUPP);
    asked(GETLINK, 0, &up, sizeof(up))->flags = ACK;   /* no request: acknowledged and nothing else */
    CHECK(sent(s) > 0 && answer(s) == 0);
    asked(SETLINK, ACK, &up, sizeof(up));   /* it is up already */
    CHECK(sent(s) > 0 && answer(s) == 0);
    CHECK(sc3(LX_socket, NETLINK, RAW, 77) == -E_PROTONOSUPPORT);
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        int mine = opened(0);
        CHECK(sc3(LX_setresuid, 1000, 1000, 1000) == 0);
        up.flags = 0;
        asked(SETLINK, ACK, &up, sizeof(up));
        attr(3, "lo", 3);
        CHECK(sent(mine) > 0 && answer(mine) == -E_PERM);
        lx_exit(g_failed);
    }
    int st = -1;
    CHECK(sc4(LX_wait4, pid, &st, 0, 0) == pid && st == 0);
    sc1(LX_close, s);
}

static void mtu_of_lo(int s, uint32_t mtu)
{
    struct ifinfomsg lo = { .index = g_lo };
    asked(SETLINK, ACK, &lo, sizeof(lo));
    attr(4, &mtu, 4);
    CHECK(sent(s) > 0 && answer(s) == 0);
}

static void news(void)
{
    int s = opened(0), hears = opened(1), other = opened(0x10);   /* links; IPv4 addresses */
    uint32_t len;
    mtu_of_lo(s, 4000);
    for (int k = 0; k < 2; k++) {
        /* Another interface may have news of its own at this moment. */
        char *at = 0;
        long left = 0;
        uint32_t want = k == 0 ? 4000 : g_mtu;
        for (;;) {
            struct nlmsghdr *h = next(hears, &at, &left);
            if (h == 0)
                break;
            const struct ifinfomsg *i = (const void *)((char *)h + 16);
            const char *mtu = has(h, 16, 4, &len);
            CHECK(h->type == NEWLINK && mtu != 0);
            if (i->index == g_lo && mtu != 0 && *(const uint32_t *)(const void *)mtu == want)
                break;
        }
        if (k == 0)
            mtu_of_lo(s, g_mtu);
    }
    CHECK(sc4(LX_recvfrom, other, g_in.b, 4096, DONTWAIT) == -E_AGAIN);
    /* The same by an option, and no more after it is taken back. */
    int group = 1;
    CHECK(sc5(LX_setsockopt, other, 270, 1, &group, 4) == 0 && sc5(LX_setsockopt, hears, 270, 2, &group, 4) == 0);
    mtu_of_lo(s, 3000);
    char *at = 0;
    long left = 0;
    CHECK(next(other, &at, &left) != 0);
    CHECK(sc4(LX_recvfrom, hears, g_in.b, 4096, DONTWAIT) == -E_AGAIN);
    mtu_of_lo(s, g_mtu);
    sc1(LX_close, s);
    sc1(LX_close, hears);
    sc1(LX_close, other);
}

int main(int argc, char **argv)
{
    static void (*const parts[])(void) = { ports, links, addrs, routes, reads, refused, news };
    static const char *const names[] = { "ports", "links", "addrs", "routes", "reads", "refused", "news" };
    (void)argc;
    (void)argv;
    if (sc1(UNSHARE, NEWNET) == 0 || sc1(UNSHARE, NEWUSER | NEWNET) == 0) {   /* lo is there, and down */
        struct ifinfomsg up = { .flags = 1, .change = 1 };
        int s = opened(0);
        asked(SETLINK, ACK, &up, sizeof(up));
        attr(3, "lo", 3);
        CHECK(sent(s) > 0 && answer(s) == 0);
        sc1(LX_close, s);
    }
    int bad = 0;
    for (int i = 0; i < 7; i++) {
        bad |= g_failed;
        g_failed = 0;
        parts[i]();
        part(names[i], bad);
    }
    lx_puts(g_failed ? "lxnetlink: FAIL\n" : "lxnetlink: ok\n");
    return g_failed;
}
