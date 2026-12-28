/*
 * lxnet.c - Networks of their own, as a container has one (docs/compat/linux/testing.md).
 *   own      a new network: its loopback alone, and down; its ports are not the machine's
 *   pair     two joined interfaces, one of them another network's: UDP and TCP across; both go when that network does
 *   join     a network entered by its file (setns), by one thread of two; a file that holds one nobody is in
 *   bridge   two networks on a bridge: to one another, and to the machine
 *   out      through the machine to its own network, once net.ipv4.ip_forward says so, and not before
 *            and what the machine asks of them is answered then too, while it is no more open to them than before;
 *            a port of the machine's leads to one, for a program that is bound to 127.0.0.1 too
 *   moves    what an interface is called and where it goes: up in the same message, by which name, and which stay
 *   leaves   what a program sent last arrives though its network has nobody left; a zombie has no network
 *   wall     a firewall of its own: what it refuses, another does not
 *   settings an interface's own under /proc/sys: which senders it believes (rp_filter), and what cannot be written
 *   ping     sockets for pings without the right to raw ones, for the groups that a network's setting names
 *   refused  what is no network, a name twice, and who may not
 */

#include "lxabi.h"

enum { AT = -100, CHLD = 17, E_PERM = 1, E_EXIST = 17, E_NODEV = 19, E_INVAL = 22, E_OPNOTSUPP = 95, E_ADDRINUSE = 98,
       E_NETUNREACH = 101, E_RESET = 104, E_REFUSED = 111, E_RANGE = 34, E_NOENT = 2, NEWNS = 0x20000,
       NEWNET = 0x40000000 };
enum { INET = 2, STREAM = 1, DGRAM = 2, RAW = 3, NETLINK = 16, CLOEXEC = 02000000, ICMP = 1 };
enum { NEWLINK = 16, DELLINK = 17, GETLINK = 18, NEWADDR = 20, NEWROUTE = 24, REQUEST = 1, ACK = 4, EXCL = 0x200,
       CREATE = 0x400, DUMP = 0x300 };
enum { A_NAME = 3, A_MASTER = 10, A_INFO = 18, A_PID = 19, A_FD = 28, UP = 1 };

struct sockaddr_in4 { uint16_t family, port; uint32_t ip; char zero[8]; };
struct pollfd_ { int fd; short events, revents; };
#define IP(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define PORT(p) ((uint16_t)((p) >> 8 | (p) << 8))
#define LOOPBACK IP(127, 0, 0, 1)

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxnet: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxnet", name);
    g_failed |= before;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static char *join3(char *out, const char *a, long n, const char *b)
{
    char digits[20];
    int k = 0;
    char *p = out;
    while (*a)
        *p++ = *a++;
    do {
        digits[k++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (k)
        *p++ = digits[--k];
    while ((*p++ = *b++)) {}
    return out;
}

static long put(const char *path, const char *text)
{
    long fd = sc4(LX_openat, AT, path, 1, 0);
    if (fd < 0)
        return fd;
    long n = sc3(LX_write, fd, text, lx_strlen(text));
    sc1(LX_close, fd);
    return n;
}

/* Which namespace a link of /proc names: the text in it, "net:[N]". */
static const char *named(const char *path, char *out)
{
    long n = sc4(LX_readlinkat, AT, path, out, 63);
    out[n < 0 ? 0 : n] = 0;
    return out;
}

static void nap(long ms)
{
    struct { long sec, ns; } t = { ms / 1000, ms % 1000 * 1000000 };
    sc2(LX_nanosleep, &t, 0);
}

/* ---- rtnetlink: one request, and the errno it is answered with ---- */

static union { char b[8192]; uint32_t align; } g_ask, g_got;   /* a dump comes in datagrams of up to 4 KiB */
#define LEN (*(uint32_t *)(void *)g_ask.b)

static void begin(int type, int flags, const void *body, uint32_t n)
{
    static uint32_t seq;
    for (uint32_t i = 0; i < 1024; i++)
        g_ask.b[i] = 0;
    LEN = 16 + n;
    *(uint16_t *)(void *)(g_ask.b + 4) = (uint16_t)type;
    *(uint16_t *)(void *)(g_ask.b + 6) = (uint16_t)(REQUEST | flags);
    *(uint32_t *)(void *)(g_ask.b + 8) = ++seq;
    for (uint32_t i = 0; i < n; i++)
        g_ask.b[16 + i] = ((const char *)body)[i];
}

/* An attribute; with nothing in it yet it is one that closed() ends. */
static uint32_t attr(int type, const void *v, uint32_t n)
{
    uint32_t at = (LEN + 3) & ~3u;
    *(uint16_t *)(void *)(g_ask.b + at) = (uint16_t)(4 + n);
    *(uint16_t *)(void *)(g_ask.b + at + 2) = (uint16_t)type;
    for (uint32_t i = 0; i < n; i++)
        g_ask.b[at + 4 + i] = ((const char *)v)[i];
    LEN = at + 4 + n;
    return at;
}
static void closed(uint32_t at) { *(uint16_t *)(void *)(g_ask.b + at) = (uint16_t)(LEN - at); }
static void word(int type, uint32_t v) { attr(type, &v, 4); }
static void text(int type, const char *s) { attr(type, s, (uint32_t)lx_strlen(s) + 1); }

static int done(void)
{
    *(uint16_t *)(void *)(g_ask.b + 6) |= ACK;
    long s = sc3(LX_socket, NETLINK, RAW | CLOEXEC, 0);
    if (s < 0)
        return (int)s;
    long n = sc6(LX_sendto, s, g_ask.b, LEN, 0, 0, 0);
    n = n < 0 ? n : sc6(LX_recvfrom, s, g_got.b, sizeof(g_got.b), 0, 0, 0);
    sc1(LX_close, s);
    return n < 20 ? 1 : *(int *)(void *)(g_got.b + 16);
}

struct ifinfo { uint8_t family, pad; uint16_t type; int32_t index; uint32_t flags, change; };

/* An interface's number by its name, and its flags; 0 if there is none of the name. */
static int index_of(const char *name, uint32_t *flags)
{
    struct ifinfo none = { 0 };
    begin(GETLINK, 0, &none, 16);
    text(A_NAME, name);
    long s = sc3(LX_socket, NETLINK, RAW | CLOEXEC, 0);
    sc6(LX_sendto, s, g_ask.b, LEN, 0, 0, 0);
    long n = sc6(LX_recvfrom, s, g_got.b, sizeof(g_got.b), 0, 0, 0);
    sc1(LX_close, s);
    struct ifinfo *i = (void *)(g_got.b + 16);
    if (n < 32 || *(uint16_t *)(void *)(g_got.b + 4) != NEWLINK)
        return 0;
    if (flags)
        *flags = i->flags;
    return i->index;
}

/* How many interfaces this network has. */
static int interfaces(void)
{
    struct ifinfo none = { 0 };
    int count = 0;
    begin(GETLINK, DUMP, &none, 16);
    long s = sc3(LX_socket, NETLINK, RAW | CLOEXEC, 0), n;
    sc6(LX_sendto, s, g_ask.b, LEN, 0, 0, 0);
    for (int over = 0; !over && (n = sc6(LX_recvfrom, s, g_got.b, sizeof(g_got.b), 0, 0, 0)) >= 16;) {
        for (char *p = g_got.b; p + 16 <= g_got.b + n; p += (*(uint32_t *)(void *)p + 3) & ~3u) {
            count += *(uint16_t *)(void *)(p + 4) == NEWLINK;
            over |= *(uint16_t *)(void *)(p + 4) == 3;
        }
    }
    sc1(LX_close, s);
    return count;
}

static int up(const char *name)
{
    struct ifinfo i = { 0 };
    i.index = index_of(name, 0);
    i.flags = i.change = UP;
    begin(NEWLINK, 0, &i, 16);
    return done();
}

static int address(const char *name, uint32_t ip, int prefix)
{
    struct { uint8_t family, prefix, flags, scope; uint32_t index; } a = { INET, (uint8_t)prefix, 0, 0, 0 };
    a.index = (uint32_t)index_of(name, 0);
    begin(NEWADDR, CREATE | EXCL, &a, 8);
    word(2, ip);
    word(1, ip);
    return done();
}

static int gateway(uint32_t ip)
{
    struct { uint8_t family, dst, src, tos, table, protocol, scope, type; uint32_t flags; } r = { INET, 0, 0, 0, 254, 3, 0, 1, 0 };
    begin(NEWROUTE, CREATE | EXCL, &r, 12);
    word(5, ip);
    return done();
}

/* A pair: `here` in this network, `there` in the network process `pid` is in, or this one for 0. */
static int pair(const char *here, const char *there, long pid)
{
    struct ifinfo none = { 0 };
    begin(NEWLINK, CREATE | EXCL, &none, 16);
    text(A_NAME, here);
    uint32_t info = attr(A_INFO, 0, 0);
    attr(1, "veth", 4);
    uint32_t data = attr(2, 0, 0), peer = attr(1, &none, 16);
    text(A_NAME, there);
    if (pid)
        word(A_PID, (uint32_t)pid);
    closed(peer);
    closed(data);
    closed(info);
    return done();
}

static int bridge(const char *name)
{
    struct ifinfo none = { 0 };
    begin(NEWLINK, CREATE | EXCL, &none, 16);
    text(A_NAME, name);
    uint32_t info = attr(A_INFO, 0, 0);
    text(1, "bridge");
    closed(info);
    return done();
}

static int one(int type, const char *name, int with, uint32_t v)
{
    struct ifinfo i = { 0 };
    i.index = index_of(name, 0);
    begin(type, 0, &i, 16);
    if (with)
        word(with, v);
    return done();
}

/* ---- what goes over a network ---- */

static long bound(int type, uint32_t ip, int port)
{
    struct sockaddr_in4 a = { INET, PORT(port), ip, { 0 } };
    long s = sc3(LX_socket, INET, type | CLOEXEC, 0);
    long r = sc3(LX_bind, s, &a, 16);
    if (r < 0) {
        sc1(LX_close, s);
        return r;
    }
    return s;
}

static int ready(long fd, int ms)
{
    struct pollfd_ p = { (int)fd, 1, 0 };
    struct { long sec, ns; } t = { ms / 1000, ms % 1000 * 1000000l };
    return sc5(LX_ppoll, &p, 1, &t, 0, 8) == 1;
}

/* One datagram to `ip`, and whether the same comes back within `tries` times half a second. */
static int echoes(uint32_t ip, int port, int tries)
{
    struct sockaddr_in4 a = { INET, PORT(port), ip, { 0 } };
    char got[8] = { 0 };
    long s = sc3(LX_socket, INET, DGRAM | CLOEXEC, 0);
    int ok = 0;
    while (!ok && tries--) {
        sc6(LX_sendto, s, "hello", 6, 0, &a, 16);
        ok = ready(s, 500) && sc6(LX_recvfrom, s, got, 8, 0x40, 0, 0) == 6 && same(got, "hello");
    }
    sc1(LX_close, s);
    return ok;
}

/* A connection to `ip` within `ms`, or an errno. */
static long reaches(uint32_t ip, int port, int ms)
{
    struct sockaddr_in4 a = { INET, PORT(port), ip, { 0 } };
    long s = sc3(LX_socket, INET, STREAM | CLOEXEC | 04000, 0);
    long rc = sc3(LX_connect, s, &a, 16);
    struct pollfd_ p = { (int)s, 4, 0 };
    struct { long sec, ns; } t = { ms / 1000, ms % 1000 * 1000000l };
    if (rc != 0 && (sc5(LX_ppoll, &p, 1, &t, 0, 8) != 1 || (p.revents & 0x18) != 0)) {
        sc1(LX_close, s);
        return -E_REFUSED;
    }
    sc3(LX_fcntl, s, 4, 0);
    return s;
}

/* A connection to a mirror there, and what is said comes back. */
static int mirrors(uint32_t ip, int port)
{
    char got[8] = { 0 };
    long s = reaches(ip, port, 3000);
    int ok = s >= 0 && sc3(LX_write, s, "hello", 6) == 6 && ready(s, 3000) && sc3(LX_read, s, got, 8) == 6 && same(got, "hello");
    if (s >= 0)
        sc1(LX_close, s);
    return ok;
}

/* Answers datagrams on `s` with themselves until it is killed. */
static int echoer(long s)
{
    char b[64];
    struct sockaddr_in4 from;
    for (;;) {
        uint32_t n = 16;
        long r = sc6(LX_recvfrom, s, b, 64, 0, &from, &n);
        if (r > 0)
            sc6(LX_sendto, s, b, r, 0, &from, 16);
    }
}

static int pings(uint32_t ip, int tries)
{
    struct sockaddr_in4 a = { INET, 0, ip, { 0 } };
    uint8_t ask[16] = { 8, 0, 0, 0, 0x5a, 0x17, 0, 1 }, got[128];
    uint32_t sum = 0;
    for (int i = 0; i < 16; i += 2)
        sum += (uint32_t)ask[i] << 8 | ask[i + 1];
    sum = ~((sum & 0xffff) + (sum >> 16));
    ask[2] = (uint8_t)(sum >> 8);
    ask[3] = (uint8_t)sum;
    long s = sc3(LX_socket, INET, RAW | CLOEXEC, ICMP);
    int ok = 0;
    while (!ok && tries--) {
        sc6(LX_sendto, s, ask, 16, 0, &a, 16);
        while (!ok && ready(s, 500)) {
            long n = sc6(LX_recvfrom, s, got, sizeof(got), 0x40, 0, 0);
            ok = n >= 36 && got[20] == 0 && got[24] == 0x5a && *(uint32_t *)(void *)(got + 12) == ip;
        }
    }
    sc1(LX_close, s);
    return ok;
}

/* ---- a container: a process in a network of its own, which does what it is told ---- */

struct box { long pid; int tell[2], say[2]; };

static long start(long flags, int (*fn)(long), long arg)
{
    long pid = sc5(LX_clone, flags | CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        g_failed = 0;
        lx_exit(fn(arg) | g_failed);
    }
    return pid;
}
static int ended(long pid)
{
    int status = -1;
    return pid > 0 && sc4(LX_wait4, pid, &status, 0, 0) == pid && status == 0;
}
static void end(long pid)
{
    sc2(LX_kill, pid, 9);
    sc4(LX_wait4, pid, 0, 0, 0);
}

/* The child says it is there, and goes on when it is told. */
static struct box g_box;
static int (*g_does)(void);
static void turn(void)
{
    char c;
    sc3(LX_write, g_box.say[1], "x", 1);
    CHECK(sc3(LX_read, g_box.tell[0], &c, 1) == 1);
}
static int boxed(long arg)
{
    (void)arg;
    turn();
    return g_does();
}
static void next(struct box *b)   /* told to go on, and until it has something to say again */
{
    char c;
    sc3(LX_write, b->tell[1], "x", 1);
    CHECK(sc3(LX_read, b->say[0], &c, 1) == 1);
}
static struct box box(int (*does)(void))
{
    char c;
    CHECK(sc2(LX_pipe2, g_box.tell, CLOEXEC) == 0 && sc2(LX_pipe2, g_box.say, CLOEXEC) == 0);
    g_does = does;
    g_box.pid = start(NEWNET, boxed, 0);
    CHECK(g_box.pid > 0 && sc3(LX_read, g_box.say[0], &c, 1) == 1);
    return g_box;
}
static int over(struct box *b)
{
    sc3(LX_write, b->tell[1], "x", 1);
    int ok = ended(b->pid);
    for (int i = 0; i < 2; i++) {
        sc1(LX_close, b->tell[i]);
        sc1(LX_close, b->say[i]);
    }
    return ok;
}

/* ---- */

static int alone(void)
{
    uint32_t flags = UP;
    char a[64], b[64];
    CHECK(interfaces() == 1 && index_of("lo", &flags) > 0 && (flags & UP) == 0);
    CHECK(!same(named("/proc/self/ns/net", a), named("/proc/1/ns/net", b)));
    struct sockaddr_in4 out = { INET, PORT(53), IP(10, 0, 2, 3), { 0 } };
    long s = sc3(LX_socket, INET, DGRAM, 0);
    CHECK(sc6(LX_sendto, s, "x", 1, 0, &out, 16) == -E_NETUNREACH);
    CHECK(up("lo") == 0);
    out.ip = LOOPBACK;
    out.port = PORT(7071);   /* the machine has it, this network has nobody there */
    CHECK(sc3(LX_connect, s, &out, 16) == 0 && sc3(LX_write, s, "x", 1) == 1);
    nap(50);
    CHECK(sc3(LX_read, s, a, 1) == -E_REFUSED);
    long mine = bound(DGRAM, LOOPBACK, 7071);
    CHECK(mine >= 0 && sc3(LX_write, s, "me", 3) == 3 && ready(mine, 2000));
    CHECK(sc3(LX_read, mine, a, 8) == 3 && same(a, "me") && bound(DGRAM, 0, 7071) == -E_ADDRINUSE);
    /* A server that ends without taking its connections: more than 16 of them hear of it in here. */
    long server = bound(STREAM, LOOPBACK, 7074), waiting[20];
    out.port = PORT(7074);
    CHECK(server >= 0 && sc2(LX_listen, server, 32) == 0);
    for (int i = 0; i < 20; i++)
        CHECK((waiting[i] = sc3(LX_socket, INET, STREAM, 0)) >= 0 && sc3(LX_connect, waiting[i], &out, 16) == 0);
    nap(50);
    sc1(LX_close, server);
    for (int i = 0; i < 20; i++)
        CHECK(ready(waiting[i], 2000) && sc3(LX_read, waiting[i], a, 1) == -E_RESET);
    return 0;
}

static void own(void)
{
    char c;
    int links_ = interfaces();
    long s = bound(DGRAM, 0, 7071);
    CHECK(s >= 0);
    struct box b = box(alone);
    CHECK(over(&b));
    CHECK(sc6(LX_recvfrom, s, &c, 1, 0x40, 0, 0) == -11 && interfaces() == links_);
    sc1(LX_close, s);
}

static int far_end(void)
{
    CHECK(interfaces() == 2 && address("eth0", IP(10, 77, 0, 2), 24) == 0 && up("eth0") == 0 && up("lo") == 0);
    turn();
    CHECK(echoes(IP(10, 77, 0, 1), 7072, 6));
    struct sockaddr_in4 to = { INET, PORT(7073), IP(10, 77, 0, 1), { 0 } };
    long s = sc3(LX_socket, INET, STREAM, 0);
    static char block[4096], back[4096];
    for (int i = 0; i < 4096; i++)
        block[i] = (char)(i * 7);
    CHECK(sc3(LX_connect, s, &to, 16) == 0);
    long sum = 0, wrong = 0;
    for (int i = 0; i < 64; i++) {
        CHECK(sc3(LX_write, s, block, 4096) == 4096);
        for (long got = 0, r; got < 4096; got += r) {
            if ((r = sc3(LX_read, s, back, 4096 - got)) <= 0)
                return 1;
            for (long k = 0; k < r; k++)
                wrong += back[k] != block[got + k];
            sum += r;
        }
    }
    CHECK(sum == 64 * 4096 && wrong == 0);
    turn();
    return 0;
}

/* One connection's bytes, back to where they come from. */
static int mirror(long s)
{
    static char b[8192];
    long c = sc4(LX_accept4, s, 0, 0, 0), n;
    while ((n = sc3(LX_read, c, b, sizeof(b))) > 0)
        CHECK(sc3(LX_write, c, b, n) == n);
    sc1(LX_close, c);
    return 0;
}
static int mirrors_of(long s)   /* the three that `out` makes; then it lets go of its network */
{
    for (int i = 0; i < 3; i++)
        mirror(s);
    return 0;
}

static void joined(void)
{
    int before = interfaces();
    struct box b = box(far_end);
    CHECK(pair("lxv0", "eth0", b.pid) == 0 && interfaces() == before + 1);
    CHECK(address("lxv0", IP(10, 77, 0, 1), 24) == 0 && up("lxv0") == 0);
    next(&b);
    long u = bound(DGRAM, IP(10, 77, 0, 1), 7072), t = bound(STREAM, IP(10, 77, 0, 1), 7073);
    CHECK(u >= 0 && t >= 0 && sc2(LX_listen, t, 1) == 0);
    long pu = start(0, echoer, u), pt = start(0, mirror, t);
    next(&b);
    CHECK(pings(IP(10, 77, 0, 2), 4));
    CHECK(over(&b) && ended(pt));
    end(pu);
    sc1(LX_close, u);
    sc1(LX_close, t);
    for (int i = 0; i < 40 && index_of("lxv0", 0); i++)
        nap(50);
    CHECK(index_of("lxv0", 0) == 0 && interfaces() == before);
}

static int g_step[2];
static char g_theirs[64], g_first[64];
static int second(void *arg)
{
    CHECK(sc2(LX_setns, (long)arg, NEWNET) == 0);
    named("/proc/thread-self/ns/net", g_theirs);
    named("/proc/self/ns/net", g_first);
    CHECK(interfaces() == 1 && up("lo") == 0);
    sc3(LX_write, g_step[1], "x", 1);
    sc1(LX_exit, 0);
    return 0;
}

static int nothing(void) { return 0; }

static int holds(long fd)
{
    uint32_t flags = 0;
    CHECK(sc2(LX_setns, fd, 0) == 0 && interfaces() == 1);
    CHECK(index_of("lo", &flags) > 0 && (flags & UP) != 0);   /* as the thread left it */
    return 0;
}

static void joins(void)
{
    static char stack[16384] __attribute__((aligned(16)));
    char path[64], mine[64], theirs[64], c;
    int links_ = interfaces();
    struct box b = box(nothing);
    long fd = sc4(LX_openat, AT, join3(path, "/proc/", b.pid, "/ns/net"), 0, 0);
    named(path, theirs);
    named("/proc/self/ns/net", mine);
    CHECK(fd >= 0 && !same(mine, theirs) && sc2(LX_pipe2, g_step, 0) == 0);
    int32_t tid[2];
    static uint64_t tcb[8];
    CHECK(lx_clone(second, stack + sizeof(stack), (void *)fd, 0x3d0f00ul, &tid[0], &tid[1], tcb) > 0);
    CHECK(sc3(LX_read, g_step[0], &c, 1) == 1);
    CHECK(same(g_theirs, theirs) && same(g_first, mine) && interfaces() == links_);
    CHECK(over(&b) && ended(start(0, holds, fd)));   /* nobody is in it: the file holds it */
    sc1(LX_close, fd);
    sc1(LX_close, g_step[0]);
    sc1(LX_close, g_step[1]);
}

static uint32_t g_at;
static int on_bridge(void)
{
    CHECK(address("eth0", g_at, 24) == 0 && up("eth0") == 0 && up("lo") == 0 && gateway(IP(10, 77, 1, 1)) == 0);
    long t = bound(STREAM, 0, 7074);
    CHECK(sc2(LX_listen, t, 4) == 0);
    turn();
    long pid = start(0, mirrors_of, t);
    sc1(LX_close, t);
    (void)pid;   /* it ends with the last connection, or with this network's first process */
    return echoer(bound(DGRAM, 0, 7074));
}
static int asks(void)
{
    g_at = IP(10, 77, 1, 3);
    CHECK(address("eth0", g_at, 24) == 0 && up("eth0") == 0 && up("lo") == 0 && gateway(IP(10, 77, 1, 1)) == 0);
    turn();
    CHECK(echoes(IP(10, 77, 1, 2), 7074, 6) && pings(IP(10, 77, 1, 1), 6));
    turn();
    CHECK(!pings(IP(10, 0, 2, 2), 2));   /* nobody forwards */
    turn();
    CHECK(pings(IP(10, 0, 2, 2), 8));    /* now the machine does, in its own name */
    CHECK(pings(IP(10, 77, 1, 1), 4) && echoes(IP(10, 77, 1, 2), 7074, 4));
    CHECK(!echoes(IP(10, 77, 1, 1), 7078, 2) && reaches(IP(10, 77, 1, 1), 7078, 800) < 0);
    return 0;
}

static struct box g_pair[2];
static void bridged(void)
{
    CHECK(bridge("lxb0") == 0 && address("lxb0", IP(10, 77, 1, 1), 24) == 0 && up("lxb0") == 0);
    g_at = IP(10, 77, 1, 2);
    g_pair[0] = box(on_bridge);
    g_pair[1] = box(asks);
    int master = index_of("lxb0", 0);
    for (int i = 0; i < 2; i++) {
        const char *name = i ? "lxv2" : "lxv1";
        CHECK(pair(name, "eth0", g_pair[i].pid) == 0 && one(NEWLINK, name, A_MASTER, (uint32_t)master) == 0 && up(name) == 0);
    }
    next(&g_pair[0]);
    sc3(LX_write, g_pair[0].tell[1], "x", 1);   /* it answers from here on, and says nothing more */
    next(&g_pair[1]);
    next(&g_pair[1]);
    CHECK(pings(IP(10, 77, 1, 2), 4) && echoes(IP(10, 77, 1, 2), 7074, 4));
}

/* The machine's port `port` leads to the guest's 7074, for the machine's own programs by 127.0.0.1; or no longer. */
static int publish(int proto, int port, int on)
{
    struct { uint16_t version, op; uint8_t proto, here; uint16_t port, to, zero; uint32_t guest; } c =
        { 11, on ? 1 : 2, (uint8_t)proto, on ? 1 : 0, (uint16_t)port, on ? 7074 : 0, 0, on ? IP(10, 77, 1, 2) : 0 };
    long fd = sc4(LX_openat, AT, "/dev/net/tapctl", 1, 0), n = sc3(LX_write, fd, &c, 16);
    sc1(LX_close, fd);
    return n == 16;
}

/* What a program of the machine's says to such a port, from any address or from 127.0.0.1 alone, comes back, and from
 * whom it was sent to. */
static int led(int type, int port, uint32_t from)
{
    struct sockaddr_in4 to = { INET, PORT(port), LOOPBACK, { 0 } }, who = { 0 };
    char got[8] = { 0 };
    int ok = 0;
    uint32_t n = 16;
    long s = bound(type, from, 0);
    if (sc3(LX_connect, s, &to, 16) == 0 && sc3(LX_getpeername, s, &who, &n) == 0 && who.ip == LOOPBACK && who.port == PORT(port))
        for (int tries = 6; !ok && tries--;) {
            sc3(LX_write, s, "hello", 6);
            n = 16;
            ok = ready(s, 500) && sc6(LX_recvfrom, s, got, 8, 0, &who, &n) == 6 && same(got, "hello") &&
                 (type == STREAM || (who.ip == LOOPBACK && who.port == PORT(port)));
        }
    sc1(LX_close, s);
    return ok;
}

/* In the network of `fd`: every connection there has ended for this side. One that waits for its last acknowledgement holds
 * the network, and has none to come once the way to it is gone (TEST-50). A line of /proc/net/tcp is 150 bytes, with the
 * state at the 34th: 06 is TIME_WAIT, which ends by itself, and 0A a listener. */
static int settled(long fd)
{
    static char b[4096];
    CHECK(sc2(LX_setns, fd, NEWNET) == 0);
    for (int i = 0; i < 100; i++) {
        long f = sc4(LX_openat, AT, "/proc/net/tcp", 0, 0), n = sc3(LX_read, f, b, sizeof(b)), open = n < 150;
        sc1(LX_close, f);
        for (long at = 150; at + 36 <= n; at += 150)
            open += b[at + 34] != '0' || (b[at + 35] != '6' && b[at + 35] != 'A');
        if (open == 0)
            return 0;
        nap(50);
    }
    return 1;
}

static void out(void)
{
    char path[64];
    long theirs = sc4(LX_openat, AT, join3(path, "/proc/", g_pair[0].pid, "/ns/net"), 0, 0);
    next(&g_pair[1]);
    long s = bound(DGRAM, 0, 7078), t = bound(STREAM, 0, 7078), pid = start(0, echoer, s);
    CHECK(sc2(LX_listen, t, 1) == 0 && put("/proc/sys/net/ipv4/ip_forward", "1\n") == 2);
    CHECK(echoes(IP(10, 77, 1, 2), 7074, 4) && pings(IP(10, 77, 1, 2), 4) && mirrors(IP(10, 77, 1, 2), 7074));
    CHECK(over(&g_pair[1]));
    CHECK(publish(17, 7079, 1) && led(DGRAM, 7079, 0) && led(DGRAM, 7079, LOOPBACK) && publish(17, 7079, 0));
    CHECK(publish(6, 7079, 1) && led(STREAM, 7079, 0) && led(STREAM, 7079, LOOPBACK));
    CHECK(ended(start(0, settled, theirs)) && publish(6, 7079, 0));
    sc1(LX_close, theirs);
    end(pid);
    sc1(LX_close, s);
    sc1(LX_close, t);
    CHECK(put("/proc/sys/net/ipv4/ip_forward", "0\n") == 2);
    end(g_pair[0].pid);
    CHECK(one(DELLINK, "lxb0", 0, 0) == 0 && index_of("lxb0", 0) == 0);
    for (int i = 0; i < 40 && (index_of("lxv1", 0) || index_of("lxv2", 0)); i++)
        nap(50);
    CHECK(index_of("lxv1", 0) == 0 && index_of("lxv2", 0) == 0);
}

/* The link `name` to the network of `fd`, to be called `as` there, and up. */
static int moved(const char *name, long fd, const char *as)
{
    struct ifinfo i = { 0 };
    i.index = index_of(name, 0);
    i.flags = i.change = UP;
    begin(NEWLINK, 0, &i, 16);
    word(A_FD, (uint32_t)fd);
    if (as)
        text(A_NAME, as);
    return done();
}
static int called(const char *name, const char *as)
{
    struct ifinfo i = { 0 };
    i.index = index_of(name, 0);
    begin(NEWLINK, 0, &i, 16);
    text(A_NAME, as);
    return done();
}
static int arrives(void)
{
    uint32_t flags = 0;
    CHECK(index_of("eth7", &flags) > 0 && (flags & UP) != 0 && interfaces() == 2);
    CHECK(pair("lxm3", "lxm4", 0) == 0);
    turn();
    CHECK(interfaces() == 5 && index_of("lxmy", &flags) > 0);
    return 0;
}

static void moves(void)
{
    char path[64], text_[256];
    uint32_t flags = 0;
    int before = interfaces();
    struct box b = box(arrives);
    long fd = sc4(LX_openat, AT, join3(path, "/proc/", b.pid, "/ns/net"), 0, 0);
    CHECK(pair("lxm0", "lxm1", 0) == 0 && up("lxm1") == 0 && bridge("lxbm") == 0);
    CHECK(one(NEWLINK, "lo", A_FD, (uint32_t)fd) == -E_INVAL && index_of("lo", &flags) > 0 && (flags & UP) != 0);
    CHECK(one(NEWLINK, "lxbm", A_FD, (uint32_t)fd) == -E_INVAL && one(DELLINK, "lxbm", 0, 0) == 0);
    CHECK(moved("lxm1", fd, "lo") == -E_EXIST && index_of("lxm1", &flags) > 0 && (flags & UP) != 0);   /* as it was */
    CHECK(called("lxm0", "sixteen-letters-") == -E_RANGE && called("lxm0", "a/b") == -E_INVAL && called("lxm0", "..") == -E_INVAL);
    CHECK(pair("sixteen-letters-", "lxm2", 0) == -E_RANGE && pair("lxm2", "a b", 0) == -E_INVAL && interfaces() == before + 2);
    struct { uint8_t family, prefix, f, scope; uint32_t index; } a = { 10, 64, 0, 0, 0 };
    static const uint8_t six[16] = { 0xfd, 0x77, [15] = 9 };
    a.index = (uint32_t)index_of("lxm0", 0);
    begin(NEWADDR, CREATE | EXCL, &a, 8);
    attr(2, six, 16);
    attr(1, six, 16);
    CHECK(done() == 0 && called("lxm0", "lxmy") == 0);
    long f = sc4(LX_openat, AT, "/proc/net/if_inet6", 0, 0), n;
    int found = 0;
    while ((n = sc3(LX_read, f, text_, 255)) > 0)
        for (long i = 0; i + 4 <= n; i++) {
            found |= text_[i] == 'l' && text_[i + 1] == 'x' && text_[i + 2] == 'm' && text_[i + 3] == 'y';
            CHECK(!(text_[i] == 'l' && text_[i + 1] == 'x' && text_[i + 2] == 'm' && text_[i + 3] == '0'));
        }
    sc1(LX_close, f);
    CHECK(found && moved("lxm1", fd, "eth7") == 0 && interfaces() == before + 1);
    next(&b);
    CHECK(moved("lxmy", fd, 0) == 0 && interfaces() == before);
    CHECK(over(&b));
    sc1(LX_close, fd);
}

/* As much as the connection takes without waiting, and then its network has nobody left. */
static int last_words(void)
{
    static char b[4096];
    long sum = 0, n;
    CHECK(address("eth0", IP(10, 77, 3, 2), 24) == 0 && up("eth0") == 0);
    turn();
    long s = reaches(IP(10, 77, 3, 1), 7079, 3000);
    CHECK(s >= 0);
    while (s >= 0 && (n = sc6(LX_sendto, s, b, sizeof(b), 0x4040, 0, 0)) > 0)
        sum += n;
    return sc3(LX_write, g_box.say[1], &sum, 8) != 8;
}

static void leaves(void)
{
    static char b[8192];
    char path[64];
    long said = 0, got = 0, n;
    struct box x = box(last_words);
    CHECK(pair("lxv0", "eth0", x.pid) == 0 && address("lxv0", IP(10, 77, 3, 1), 24) == 0 && up("lxv0") == 0);
    long t = bound(STREAM, IP(10, 77, 3, 1), 7079);
    CHECK(sc2(LX_listen, t, 1) == 0);
    next(&x);
    sc3(LX_write, x.tell[1], "x", 1);
    long c = sc4(LX_accept4, t, 0, 0, 0);
    CHECK(c >= 0 && sc3(LX_read, x.say[0], &said, 8) == 8 && said > 0);
    nap(300);   /* it has ended, and nobody has heard so: a zombie, which is in no network */
    CHECK(sc4(LX_openat, AT, join3(path, "/proc/", x.pid, "/ns/net"), 0, 0) == -E_NOENT);
    CHECK(index_of("lxv0", 0) > 0);   /* what it said last is still on the way */
    while ((n = sc3(LX_read, c, b, sizeof(b))) > 0)
        got += n;
    CHECK(n == 0 && got == said);
    sc1(LX_close, c);
    sc1(LX_close, t);
    for (int i = 0; i < 100 && index_of("lxv0", 0) > 0; i++)
        nap(50);
    CHECK(index_of("lxv0", 0) == 0);
    CHECK(over(&x));
}

static int filter(const char *verb)
{
    const char *const v[] = { "/sbin/vmctl", "filter", verb, "host", "out", "udp", "any", "any", "7076", "drop", 0 };
    const char *const e[] = { "PATH=/bin:/sbin", 0 };
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        sc3(LX_execve, v[0], v, e);
        lx_exit(127);
    }
    return ended(pid);
}

static int walled(void)
{
    CHECK(address("eth0", IP(10, 77, 2, 2), 24) == 0 && up("eth0") == 0 && up("lo") == 0);
    long pid = start(0, echoer, bound(DGRAM, 0, 7076));
    turn();
    CHECK(echoes(IP(10, 77, 2, 1), 7076, 6) && filter("add"));
    CHECK(!echoes(IP(10, 77, 2, 1), 7076, 2) && pings(IP(10, 77, 2, 1), 4));
    turn();   /* the machine's turn to ask */
    CHECK(filter("del") && echoes(IP(10, 77, 2, 1), 7076, 6));
    end(pid);
    return 0;
}

static void wall(void)
{
    struct box b = box(walled);
    CHECK(pair("lxv0", "eth0", b.pid) == 0 && address("lxv0", IP(10, 77, 2, 1), 24) == 0 && up("lxv0") == 0);
    long pid = start(0, echoer, bound(DGRAM, IP(10, 77, 2, 1), 7076));
    next(&b);
    next(&b);
    CHECK(echoes(IP(10, 77, 2, 2), 7076, 6));   /* that rule is not the machine's */
    CHECK(over(&b));
    end(pid);
}

static char g_said[64];
static const char *get(const char *path)
{
    long fd = sc4(LX_openat, AT, path, 0, 0), n = fd < 0 ? fd : sc3(LX_read, fd, g_said, 63);
    if (fd >= 0)
        sc1(LX_close, fd);
    g_said[n < 0 ? 0 : n] = 0;
    return n < 0 ? "?" : g_said;
}

/* Sends from an address of its own, and from one that nobody told the machine of. */
static int stranger(void)
{
    CHECK(address("eth0", IP(10, 79, 0, 2), 24) == 0 && up("eth0") == 0);
    CHECK(pair("own0", "own1", 0) == 0 && address("own0", IP(10, 79, 9, 9), 32) == 0 && up("own0") == 0 && up("own1") == 0);
    struct sockaddr_in4 to = { INET, PORT(7081), IP(10, 79, 0, 1), { 0 } };
    long known = bound(DGRAM, IP(10, 79, 0, 2), 7082), strange = bound(DGRAM, IP(10, 79, 9, 9), 7083);
    CHECK(known >= 0 && strange >= 0);
    for (int i = 0; i < 5; i++) {
        turn();
        sc6(LX_sendto, strange, "s", 1, 0, &to, 16);
        sc6(LX_sendto, known, "k", 1, 0, &to, 16);
    }
    turn();
    return 0;
}

/* What comes in on `s` in one turn of `b`: 1 for the stranger's, 2 for the other's. */
static int heard(struct box *b, long s)
{
    int got = 0;
    char c;
    next(b);   /* it has sent */
    while (ready(s, got & 2 ? 100 : 2000) && sc6(LX_recvfrom, s, &c, 1, 0x40, 0, 0) == 1)
        got |= c == 's' ? 1 : 2;
    return got;
}

static void settings(void)
{
#define CONF "/proc/sys/net/ipv4/conf/"
    struct box b = box(stranger);
    CHECK(pair("lxr0", "eth0", b.pid) == 0 && address("lxr0", IP(10, 79, 0, 1), 24) == 0 && up("lxr0") == 0);
    long s = bound(DGRAM, IP(10, 79, 0, 1), 7081);
    CHECK(s >= 0 && same(get(CONF "lxr0/rp_filter"), "0\n") && same(get(CONF "all/rp_filter"), "0\n"));
    next(&b);
    heard(&b, s);   /* one of the first two is lost while the machine's address is asked for */
    CHECK(heard(&b, s) == 3);
    CHECK(put(CONF "lxr0/rp_filter", "1\n") == 2 && same(get(CONF "lxr0/rp_filter"), "1\n"));   /* the way back is another */
    CHECK(heard(&b, s) == 2);
    CHECK(put(CONF "lxr0/rp_filter", "2") == 1 && heard(&b, s) == 3);   /* any way back will do: the default one */
    CHECK(put(CONF "lxr0/rp_filter", "3") == -E_INVAL && put(CONF "lxr0/rp_filter", "x") == -E_INVAL);
    CHECK(put(CONF "lxr0/arp_notify", "1") == 1 && same(get(CONF "lxr0/arp_notify"), "1\n"));
    CHECK(same(get(CONF "lxr0/forwarding"), "0\n") && put(CONF "lxr0/forwarding", "1") == -E_INVAL);
    CHECK(same(get(CONF "default/arp_notify"), "0\n") && same(get(CONF "lo/rp_filter"), "0\n"));
    CHECK(same(get(CONF "lxr1/rp_filter"), "?") && put(CONF "lxr0/rp_filter", "0") == 1 && heard(&b, s) == 3);
    CHECK(over(&b));
    sc1(LX_close, s);
    for (int i = 0; i < 40 && index_of("lxr0", 0); i++)
        nap(50);
    CHECK(same(get(CONF "lxr0/rp_filter"), "?"));
}

/* A ping socket of `kind` (SOCK_DGRAM, IPPROTO_ICMP) asks `ip`: the answer comes without an IP header, with the number
 * that the socket has, whatever the program wrote there, and to nobody else. */
static int asks_by(long s, long other, uint32_t ip)
{
    struct sockaddr_in4 a = { INET, 0, ip, { 0 } }, me;
    uint32_t n = 16;
    uint8_t ask[12] = { 8, 0, 0, 0, 0xff, 0xff, 0, 3, 'a', 'b', 'c', 'd' }, got[64];
    if (sc6(LX_sendto, s, ask, 12, 0, &a, 16) != 12 || !ready(s, 3000))
        return 0;
    long r = sc6(LX_recvfrom, s, got, sizeof(got), 0x40, 0, 0);
    CHECK(sc3(LX_getsockname, s, &me, &n) == 0 && me.port != 0);
    CHECK(r == 12 && got[0] == 0 && *(uint16_t *)(void *)(got + 4) == me.port && got[7] == 3 && got[11] == 'd');
    CHECK(!ready(other, 50));
    return r == 12;
}

static int pinger(void)
{
#define GROUPS "/proc/sys/net/ipv4/ping_group_range"
    CHECK(up("lo") == 0 && same(get(GROUPS), "1\t0\n") && sc3(LX_socket, INET, DGRAM, ICMP) == -13);
    CHECK(put(GROUPS, "5") == -E_INVAL && put(GROUPS, "0 99999999999") == -E_INVAL && put(GROUPS, "0 -1") == -E_INVAL);
    CHECK(put(GROUPS, "1000 1001\n") == 10 && same(get(GROUPS), "1000\t1001\n") && sc3(LX_socket, INET, DGRAM, ICMP) == -13);
    CHECK(sc3(LX_setresgid, 1001, 1001, 1001) == 0 && sc3(LX_setresuid, 1000, 1000, 1000) == 0);
    long s = sc3(LX_socket, INET, DGRAM, ICMP), other = sc3(LX_socket, INET, DGRAM, ICMP);
    CHECK(s >= 0 && other >= 0 && sc3(LX_socket, INET, RAW, ICMP) == -E_PERM);
    CHECK(asks_by(s, other, LOOPBACK) && asks_by(other, s, LOOPBACK));
    uint8_t answer[8] = { 0 };   /* only questions can be sent */
    struct sockaddr_in4 a = { INET, 0, LOOPBACK, { 0 } };
    CHECK(sc6(LX_sendto, s, answer, 8, 0, &a, 16) == -E_INVAL && put(GROUPS, "0 0") < 0);
    return 0;
}

static void ping(void)
{
    struct box b = box(pinger);
    CHECK(over(&b) && same(get(GROUPS), "1\t0\n")); /* each network's own */
}

static int nobody(long fd)
{
    CHECK(sc3(LX_setresuid, 1000, 1000, 1000) == 0);
    CHECK(sc1(LX_unshare, NEWNET) == -E_PERM && sc2(LX_setns, fd, 0) == -E_PERM);
    CHECK(sc5(LX_clone, NEWNET | CHLD, 0, 0, 0, 0) == -E_PERM && pair("lxv5", "lxv6", 0) == -E_PERM && bridge("lxb5") == -E_PERM);
    CHECK(put("/proc/sys/net/ipv4/ip_forward", "1\n") < 0);
    return 0;
}

static void refused(void)
{
    long uts = sc4(LX_openat, AT, "/proc/self/ns/uts", 0, 0), net = sc4(LX_openat, AT, "/proc/self/ns/net", 0, 0);
    for (int i = 0; i < 100 && index_of("lxv0", 0) > 0; i++)   /* the last container's network goes after it */
        nap(50);
    int before = interfaces();
    CHECK(sc2(LX_setns, uts, NEWNET) == -E_INVAL && sc2(LX_setns, net, NEWNS) == -E_INVAL);
    CHECK(pair("lxv3", "lxv3", 0) == -E_EXIST && pair("lxv3", "lo", 0) == -E_EXIST && interfaces() == before);
    CHECK(pair("lxv3", "lxv4", 0) == 0 && pair("lxv3", "lxv7", 0) == -E_EXIST && interfaces() == before + 2);
    CHECK(one(NEWLINK, "lxv3", A_FD, (uint32_t)uts) == -E_INVAL && one(NEWLINK, "lo", A_FD, (uint32_t)net) <= 0);
    CHECK(one(DELLINK, "lxv4", 0, 0) == 0 && interfaces() == before && one(DELLINK, "lo", 0, 0) == -E_OPNOTSUPP);
    CHECK(ended(start(0, nobody, net)));
    sc1(LX_close, uts);
    sc1(LX_close, net);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("own", own);
    part("pair", joined);
    part("join", joins);
    part("bridge", bridged);
    part("out", out);
    part("moves", moves);
    part("leaves", leaves);
    part("wall", wall);
    part("settings", settings);
    part("ping", ping);
    part("refused", refused);
    lx_puts(g_failed ? "lxnet: FAIL\n" : "lxnet: ok\n");
    return g_failed;
}
