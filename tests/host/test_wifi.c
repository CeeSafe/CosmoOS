/*
 * test_wifi.c - The wifi command (userland/system/wifi.cee; docs/userland/design.md, "wifi") run whole on the host,
 * /dev/net/wlan the test's: what it prints of each state the kernel can tell, what it says of each refusal, and how it
 * ends.
 */

#include "harness.h"

#include <cosmo/syscall.h>
#include <kernel/errno.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cosmo_program_main(int argc, char **argv);

static char g_out[8192], g_err[1024], g_cmd[256], g_cmds[1024];
static const char *g_state = "", *g_state_after;   /* the second: what the node says once a scan was asked for */
static long g_open_rc, g_scan_rc, g_read_rc, g_leave_rc;
static long g_join_rc[4];                           /* what the nth join of a run is answered with */
static unsigned g_opens, g_closes, g_reads, g_scans, g_joins;

/* The files the command reads and writes, the test's. */
static struct vfile {
    const char *path;
    char data[4096];
    long len, at;
    bool there;
    unsigned mode;
    long open_rc;   /* what making it anew says when not 0 */
} g_fs[5] = {
    { .path = "/etc/wifi.conf" }, { .path = "/etc/wifi.conf.new" }, { .path = "/usr/share/svc/wifi" },
    { .path = "/etc/svc/wifi" }, { .path = "/etc/svc/wifi.new" },
};
#define CONF (&g_fs[0])
#define SVC (&g_fs[3])
static struct vfile *file_of(const char *path)
{
    for (unsigned i = 0; i < 5; i++)
        if (strcmp(path, g_fs[i].path) == 0)
            return &g_fs[i];
    EXPECT(!"a file the command has no business with");
    return &g_fs[1];
}
static void file_set(struct vfile *f, const char *text)
{
    f->there = text != NULL;
    f->len = text != NULL ? (long)strlen(text) : 0;
    if (text != NULL)
        memcpy(f->data, text, strlen(text));
    f->data[f->len] = '\0';
}

/* The terminal: what is typed, whether it is one, and what was done to its echo. */
static const char *g_typed = "";
static size_t g_typed_at;
static bool g_terminal;
static unsigned g_echo_off, g_echo_back;
static bool g_echo = true;

long cosmo_open(const char *path, int flags, unsigned mode)
{
    if (strcmp(path, "/dev/net/wlan") != 0) {
        struct vfile *f = file_of(path);
        if ((flags & COSMO_O_CREAT) == 0) {
            EXPECT(flags == COSMO_O_RDONLY);
            if (!f->there)
                return -ENOENT;
        } else {
            EXPECT(flags == (COSMO_O_WRONLY | COSMO_O_CREAT | COSMO_O_TRUNC));
            if (f->open_rc != 0)
                return f->open_rc;
            f->there = true;
            f->len = 0;
            f->mode = mode;
        }
        f->at = 0;
        return 10 + (f - g_fs);
    }
    EXPECT(flags == COSMO_O_RDWR);
    g_opens++;
    return g_open_rc != 0 ? g_open_rc : 7;
}
long cosmo_read(int h, void *buf, size_t len)
{
    if (h == 0) {
        /* The passphrase is read while the terminal does not echo. */
        EXPECT(len == 1 && (!g_terminal || !g_echo));
        if (g_typed[g_typed_at] == '\0')
            return 0;
        *(char *)buf = g_typed[g_typed_at++];
        return 1;
    }
    if (h >= 10) {
        struct vfile *f = &g_fs[h - 10];
        long n = f->len - f->at < (long)len ? f->len - f->at : (long)len;
        memcpy(buf, f->data + f->at, (size_t)n);
        f->at += n;
        return n;
    }
    EXPECT(h == 7 && len >= 8192);   /* the state is read whole */
    g_reads++;
    if (g_read_rc != 0)
        return g_read_rc;
    memcpy(buf, g_state, strlen(g_state));
    return (long)strlen(g_state);
}
long cosmo_write(int h, const void *buf, size_t len)
{
    if (h >= 10) {
        struct vfile *f = &g_fs[h - 10];
        EXPECT(f->len + (long)len < (long)sizeof(f->data));
        memcpy(f->data + f->len, buf, len);
        f->len += (long)len;
        f->data[f->len] = '\0';
        return (long)len;
    }
    if (h != 7) {
        EXPECT(h == 1 || h == 2);
        if (len > 10 && memcmp(buf, "Passphrase", 10) == 0)
            EXPECT(!g_terminal || !g_echo);   /* the echo is off before the prompt is seen */
        strncat(h == 1 ? g_out : g_err, buf, len);
        return (long)len;
    }
    EXPECT(len < sizeof(g_cmd) && len != 0 && ((const char *)buf)[len - 1] == '\n');   /* one command, one line */
    memcpy(g_cmd, buf, len);
    g_cmd[len] = '\0';
    strcat(g_cmds, g_cmd);
    if (strncmp(g_cmd, "scan", 4) == 0) {
        g_scans++;
        if (g_scan_rc != 0)
            return g_scan_rc;
        if (g_state_after != NULL)
            g_state = g_state_after;
        return (long)len;
    }
    if (strncmp(g_cmd, "join ", 5) == 0) {
        long rc = g_join_rc[g_joins < 4 ? g_joins : 3];
        g_joins++;
        return rc != 0 ? rc : (long)len;
    }
    EXPECT(strcmp(g_cmd, "leave\n") == 0);
    return g_leave_rc != 0 ? g_leave_rc : (long)len;
}
long cosmo_close(int h)
{
    if (h >= 10)
        return 0;
    EXPECT(h == 7);
    g_closes++;
    return 0;
}
long cosmo_unlink(const char *path)
{
    file_of(path)->there = false;
    return 0;
}
long cosmo_rename(const char *from, const char *to)
{
    struct vfile *a = file_of(from), *b = file_of(to);
    EXPECT(a->there);
    memcpy(b->data, a->data, sizeof(a->data));
    b->len = a->len;
    b->mode = a->mode;
    b->there = true;
    a->there = false;
    return 0;
}

#include <termios.h>
int tcgetattr(int fd, struct termios *t)
{
    EXPECT(fd == 0);
    if (!g_terminal)
        return -1;
    memset(t, 0, sizeof(*t));
    t->c_lflag = g_echo ? ECHO | ICANON | ISIG : 0;
    t->c_cc[VMIN] = 4;   /* whatever was left there */
    return 0;
}
int tcsetattr(int fd, int actions, const struct termios *t)
{
    /* The echo, the line at a time and the keys that are signals go off together, for a read of one key at a
     * time, and come back together. */
    const unsigned three = ECHO | ICANON | ISIG;
    EXPECT(fd == 0 && actions == TCSANOW && g_terminal);
    EXPECT((t->c_lflag & three) == three ? t->c_cc[VMIN] == 4 : (t->c_lflag & three) == 0 && t->c_cc[VMIN] == 1 && t->c_cc[VTIME] == 0);
    bool echo = (t->c_lflag & ECHO) != 0;
    if (g_echo && !echo)
        g_echo_off++;
    if (!g_echo && echo)
        g_echo_back++;
    g_echo = echo;
    return 0;
}

static int run3(const char *arg, const char *also, const char *third)
{
    char name[] = "wifi", a[80] = "", b[80] = "", c[80] = "";
    char *argv[5] = { name, a, b, c, NULL };
    int argc = 1;
    if (arg != NULL)
        strcpy(a, arg), argc = 2;
    if (also != NULL)
        strcpy(b, also), argc = 3;
    if (third != NULL)
        strcpy(c, third), argc = 4;
    g_out[0] = g_err[0] = g_cmd[0] = g_cmds[0] = '\0';
    g_opens = g_closes = g_reads = g_scans = g_joins = 0;
    g_typed_at = 0;
    g_echo_off = g_echo_back = 0;
    int rc = cosmo_program_main(argc, argv);
    EXPECT(g_opens == g_closes + (g_open_rc != 0 ? 1 : 0));
    EXPECT(g_echo);   /* however it ended, the terminal echoes again */
    return rc;
}
static int run(const char *arg, const char *also) { return run3(arg, also, NULL); }

#define ADAPTER "wlan0 3c:a9:f4:00:11:22 idle scans=1 error=0\n"

static void test_table(void)
{
    /* As the kernel tells them, in the order it heard them; printed strongest first, each kind by its name. */
    g_state = ADAPTER
              "bss 00:1d:7e:aa:bb:01 11 -80 open join 3 43616665\n"
              "bss 00:1d:7e:aa:bb:02 36 -48 wpa2 join 0 486f6d65\n"
              "bss 00:1d:7e:aa:bb:03 1 -85 enterprise nojoin 1 4f6666696365\n"
              "bss 00:1d:7e:aa:bb:04 149 -60 wpa2/wpa3 join 0 -\n"
              "bss 00:1d:7e:aa:bb:05 6 -61 wpa3 nojoin 0 4e6577\n"
              "bss 00:1d:7e:aa:bb:06 6 -62 wep nojoin 0 4f6c64\n"
              "bss 00:1d:7e:aa:bb:07 6 -63 wpa nojoin 0 546b6970\n"
              "bss 00:1d:7e:aa:bb:08 6 -64 other nojoin 0 4f6464\n";
    EXPECT(run(NULL, NULL) == 0 && g_scans == 0 && g_reads == 1 && g_err[0] == '\0');
    EXPECT(strcmp(g_out,
                  "wlan0  3c:a9:f4:00:11:22\n"
                  "NETWORK                           SIGNAL    CHANNEL  SECURITY\n"
                  "Home                              -48 dBm        36  WPA2\n"
                  "(hidden)                          -60 dBm       149  WPA2/WPA3\n"
                  "New                               -61 dBm         6  WPA3 (cannot be joined yet)\n"
                  "Old                               -62 dBm         6  WEP (cannot be joined yet)\n"
                  "Tkip                              -63 dBm         6  WPA (cannot be joined yet)\n"
                  "Odd                               -64 dBm         6  other (cannot be joined yet)\n"
                  "Cafe                              -80 dBm        11  none\n"
                  "Office                            -85 dBm         1  802.1X (cannot be joined yet)\n") == 0);
    char first[sizeof(g_out)];
    strcpy(first, g_out);
    EXPECT(run("status", NULL) == 0 && strcmp(first, g_out) == 0 && g_scans == 0);
    /* With a scan first: the command, then the same table. */
    EXPECT(run("scan", NULL) == 0 && strcmp(g_cmd, "scan\n") == 0 && g_scans == 1 && strcmp(first, g_out) == 0);
}

static void test_names(void)
{
    /* A name of 32 bytes fills its column; UTF-8 is printed as it is; a control character, which would move the
     * terminal's cursor, is a `?`, and so is what is no hexadecimal. */
    g_state = ADAPTER
              "bss 00:1d:7e:aa:bb:01 1 -50 open join 0 3132333435363738393031323334353637383930313233343536373839303132\n"
              "bss 00:1d:7e:aa:bb:02 1 -51 open join 0 43616620c3a9\n"
              "bss 00:1d:7e:aa:bb:03 1 -52 open join 0 1b5b324a0a7f41\n"
              "bss 00:1d:7e:aa:bb:04 1 -53 open join 0 4a6f65277320576946692021\n";
    EXPECT(run(NULL, NULL) == 0);
    EXPECT(strstr(g_out, "\n12345678901234567890123456789012  -50 dBm         1  none\n") != NULL);
    EXPECT(strstr(g_out, "\nCaf \xc3\xa9                            -51 dBm") != NULL);
    EXPECT(strstr(g_out, "\n?[2J??A                           -52 dBm") != NULL);
    EXPECT(strstr(g_out, "\nJoe's WiFi !                      -53 dBm") != NULL);
    EXPECT(strchr(g_out, 0x1b) == NULL);
}

static void test_states(void)
{
    /* No adapter. */
    g_state = "";
    EXPECT(run(NULL, NULL) == 1 && g_out[0] == '\0' && strcmp(g_err, "wifi: no Wi-Fi adapter\n") == 0);
    g_scan_rc = -ENODEV;
    EXPECT(run("scan", NULL) == 1 && strcmp(g_err, "wifi: no Wi-Fi adapter\n") == 0 && g_scans == 1);
    g_scan_rc = 0;
    /* An adapter that has heard nothing, and one that is scanning. */
    g_state = "wlan0 3c:a9:f4:00:11:22 idle scans=0 error=0\n";
    EXPECT(run(NULL, NULL) == 0 && strcmp(g_out, "wlan0  3c:a9:f4:00:11:22\n  no network heard\n") == 0);
    g_state = "wlan0 3c:a9:f4:00:11:22 scanning scans=0 error=0\n";
    EXPECT(run(NULL, NULL) == 0 && strcmp(g_out, "wlan0  3c:a9:f4:00:11:22  scanning\n  no network heard\n") == 0);
    /* One whose chip has not been started yet, so that its driver does not know its address. */
    g_state = "wlan0 - idle scans=0 error=0\n";
    EXPECT(run(NULL, NULL) == 0 && strcmp(g_out, "wlan0\n  no network heard\n") == 0);
    g_state = "wlan0 - scanning scans=0 error=0\n";
    EXPECT(run(NULL, NULL) == 0 && strcmp(g_out, "wlan0  scanning\n  no network heard\n") == 0);
    /* An adapter that has joined a network: said under its own line, before what it hears. */
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:01 11 -80 open join 3 43616665\n"
              "link wlan0 joined 00:1d:7e:aa:bb:01 11 -80 error=0 rx=120 tx=98 dropped=0 43616665\n";
    EXPECT(run(NULL, NULL) == 0 && g_err[0] == '\0');
    EXPECT(strcmp(g_out, "wlan0  3c:a9:f4:00:11:22\n"
                         "  joined Cafe, channel 11, -80 dBm\n"
                         "NETWORK                           SIGNAL    CHANNEL  SECURITY\n"
                         "Cafe                              -80 dBm        11  none\n") == 0);
    /* One that is on its way, and each way of not being there, in words; a name that would move the cursor. */
    static const struct { const char *link, *line; } links[] = {
        { "link wlan0 joining 00:1d:7e:aa:bb:01 11 -80 error=0 rx=0 tx=0 dropped=0 43616665\n", "  joining Cafe\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=0 rx=0 tx=0 dropped=0 43616665\n", "  not joined to Cafe: looking for it\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=-129 rx=0 tx=0 dropped=0 43616665\n",
          "  not joined to Cafe: the passphrase is not the network's\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=-110 rx=0 tx=0 dropped=0 43616665\n",
          "  not joined to Cafe: the access point does not answer\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=-111 rx=0 tx=0 dropped=0 43616665\n",
          "  not joined to Cafe: the access point refuses the station\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=-104 rx=0 tx=0 dropped=0 43616665\n",
          "  not joined to Cafe: the access point sent the station away\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=-113 rx=0 tx=0 dropped=0 43616665\n",
          "  not joined to Cafe: the network is out of range\n" },
        { "link wlan0 down 00:1d:7e:aa:bb:01 11 -80 error=-5 rx=0 tx=0 dropped=0 43616665\n", "  not joined to Cafe\n" },
        { "link wlan0 joined 00:1d:7e:aa:bb:01 11 -80 error=0 rx=0 tx=0 dropped=0 1b5b324a41\n", "  joined ?[2JA, channel 11, -80 dBm\n" },
        { "link wlan0 joined\n", "" }, { "link\n", "" },
    };
    for (unsigned i = 0; i < sizeof(links) / sizeof(links[0]); i++) {
        char state[512], want[512];
        snprintf(state, sizeof(state), "%s%s", ADAPTER, links[i].link);
        snprintf(want, sizeof(want), "wlan0  3c:a9:f4:00:11:22\n%s  no network heard\n", links[i].line);
        g_state = state;
        EXPECT(run(NULL, NULL) == 0 && strcmp(g_out, want) == 0);
    }
    /* The second adapter's is not the first's. */
    g_state = ADAPTER "wlan1 02:00:00:00:00:09 idle scans=0 error=0\n"
              "link wlan1 joining 00:1d:7e:aa:bb:01 11 -80 error=0 rx=0 tx=0 dropped=0 43616665\n";
    EXPECT(run(NULL, NULL) == 0);
    EXPECT(strcmp(g_out, "wlan0  3c:a9:f4:00:11:22\n  no network heard\n"
                         "wlan1  02:00:00:00:00:09\n  joining Cafe\n  no network heard\n") == 0);
    /* Two adapters, each with what it heard. */
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:01 11 -80 open join 3 43616665\n"
              "wlan1 02:00:00:00:00:09 idle scans=0 error=0\n"
              "bss 00:1d:7e:aa:bb:02 36 -48 wpa2 join 0 486f6d65\n"
              "bss 00:1d:7e:aa:bb:01 11 -70 open join 3 43616665\n";
    EXPECT(run(NULL, NULL) == 0);
    EXPECT(strcmp(g_out,
                  "wlan0  3c:a9:f4:00:11:22\n"
                  "NETWORK                           SIGNAL    CHANNEL  SECURITY\n"
                  "Cafe                              -80 dBm        11  none\n"
                  "wlan1  02:00:00:00:00:09\n"
                  "NETWORK                           SIGNAL    CHANNEL  SECURITY\n"
                  "Home                              -48 dBm        36  WPA2\n"
                  "Cafe                              -70 dBm        11  none\n") == 0);
    /* Lines that are no network's are left out: a newer kernel's, or a line cut short. */
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:01 11 -80 open join 3\n" "bss\n" "bss 00:1d:7e:aa:bb:02 x -48 wpa2 join 0 486f6d65\n"
              "bss 00:1d:7e:aa:bb:03 36 -4x8 wpa2 join 0 486f6d65\n" "\n"
              "bss 00:1d:7e:aa:bb:04 36 -48 wpa2 join 0 486f6d65";
    EXPECT(run(NULL, NULL) == 0 && strstr(g_out, "Home  ") != NULL && strstr(g_out, "Cafe") == NULL);
    unsigned rows = 0;
    for (const char *at = g_out; *at != '\0'; at++)
        rows += *at == '\n';
    EXPECT(rows == 3);
    /* A network before any adapter is nobody's. */
    g_state = "bss 00:1d:7e:aa:bb:02 36 -48 wpa2 join 0 486f6d65\n";
    EXPECT(run(NULL, NULL) == 1 && g_out[0] == '\0');
}

static void test_refusals(void)
{
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:02 36 -48 wpa2 join 0 486f6d65\n";
    EXPECT(run("join", NULL) == 2 && g_opens == 0 &&
           strcmp(g_err, "wifi: usage: wifi [scan | join NAME [PASSPHRASE] | leave | forget NAME | up]\n") == 0);
    EXPECT(run("leave", "now") == 2 && run("forget", NULL) == 2 && run("up", "now") == 2 && run("list", NULL) == 2);
    EXPECT(run3("forget", "a", "b") == 2 && g_opens == 0);
    EXPECT(run("scan", "now") == 2 && g_opens == 0 && g_out[0] == '\0');
    g_open_rc = -ENOENT;
    EXPECT(run(NULL, NULL) == 1 && strcmp(g_err, "wifi: this system has no Wi-Fi support\n") == 0);
    g_open_rc = -EACCES;
    EXPECT(run("scan", NULL) == 1 && strstr(g_err, "only root") != NULL && g_scans == 0);
    g_open_rc = -EPERM;
    EXPECT(run(NULL, NULL) == 1 && strstr(g_err, "only root") != NULL);
    g_open_rc = -EIO;
    EXPECT(run(NULL, NULL) == 1 && strncmp(g_err, "wifi: /dev/net/wlan: ", 21) == 0 && g_out[0] == '\0');
    g_open_rc = 0;
    /* A scan that could not be: said, and what was heard before is still shown. */
    g_scan_rc = -ENOENT;
    EXPECT(run("scan", NULL) == 1 && strstr(g_err, "firmware file is not in /lib/firmware") != NULL);
    EXPECT(strstr(g_out, "Home  ") != NULL);
    g_scan_rc = -ETIMEDOUT;
    EXPECT(run("scan", NULL) == 1 && strstr(g_err, "did not finish") != NULL && strstr(g_out, "Home  ") != NULL);
    g_scan_rc = -EIO;
    EXPECT(run("scan", NULL) == 1 && strncmp(g_err, "wifi: scan: ", 12) == 0 && strstr(g_out, "Home  ") != NULL);
    /* One that runs already is no failure. */
    g_scan_rc = -EBUSY;
    EXPECT(run("scan", NULL) == 0 && strstr(g_err, "running already") != NULL && strstr(g_out, "Home  ") != NULL);
    g_scan_rc = 0;
    g_read_rc = -EIO;
    EXPECT(run(NULL, NULL) == 1 && strncmp(g_err, "wifi: /dev/net/wlan: ", 21) == 0 && g_out[0] == '\0');
    g_read_rc = 0;
}

#define HEARD ADAPTER \
    "bss 00:1d:7e:aa:bb:01 11 -80 open join 3 43616665\n" \
    "bss 00:1d:7e:aa:bb:02 36 -48 wpa2 join 0 486f6d65\n" \
    "bss 00:1d:7e:aa:bb:05 6 -61 wpa3 nojoin 0 4e6577\n"
#define PASS_HEX "636f72726563742d686f727365"   /* correct-horse */

static void fresh(void)
{
    for (unsigned i = 0; i < 5; i++) {
        file_set(&g_fs[i], NULL);
        g_fs[i].open_rc = 0;
        g_fs[i].mode = 0;
    }
    file_set(&g_fs[2], "exec /sbin/wifi up\nprivileges net\nrestart never\n");
    g_state = HEARD;
    g_state_after = NULL;
    g_typed = "";
    g_terminal = false;
    memset(g_join_rc, 0, sizeof(g_join_rc));
    g_scan_rc = g_leave_rc = g_open_rc = g_read_rc = 0;
}

/* Joining: what the kernel is asked, where the passphrase comes from, and what is kept. */
static void test_join(void)
{
    fresh();
    /* An open network: joined with no passphrase, kept, and the service that joins at a start switched on. */
    EXPECT(run("join", "Cafe") == 0 && strcmp(g_cmds, "join 43616665\n") == 0 && g_err[0] == '\0');
    EXPECT(strcmp(g_out, "wifi: joined Cafe\n"
                         "wifi: this network will be joined at every start (the service `wifi`)\n") == 0);
    EXPECT(CONF->there && CONF->mode == 0600 && strstr(CONF->data, "\nnetwork 43616665 -\n") != NULL && !g_fs[1].there);
    EXPECT(SVC->there && strcmp(SVC->data, g_fs[2].data) == 0 && !g_fs[4].there);
    /* One with a passphrase, given: both in hexadecimal; kept before the other, and the service is on already. */
    EXPECT(run3("join", "Home", "correct-horse") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0);
    EXPECT(strcmp(g_out, "wifi: joined Home\n") == 0);
    EXPECT(strstr(CONF->data, "\nnetwork 486f6d65 " PASS_HEX "\nnetwork 43616665 -\n") != NULL);
    /* Again without one: the kept one is used, and nobody is asked. */
    g_terminal = true;
    g_typed = "never-read\n";
    EXPECT(run("join", "Home") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0 && g_err[0] == '\0' &&
           g_typed_at == 0 && g_echo_off == 0);
    /* The first again: it moves to the front, and nothing is kept twice. */
    EXPECT(run("join", "Cafe") == 0);
    EXPECT(strstr(CONF->data, "\nnetwork 43616665 -\nnetwork 486f6d65 " PASS_HEX "\n") != NULL);
    EXPECT(strstr(strstr(CONF->data, "network 43616665") + 1, "network 43616665") == NULL);

    /* Not kept and not given: asked for on the terminal, which does not echo meanwhile and does again after. */
    fresh();
    g_terminal = true;
    g_typed = "correct-horse\r\n";
    EXPECT(run("join", "Home") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0);
    EXPECT(strcmp(g_err, "Passphrase for Home: \n") == 0 && g_echo_off == 1 && g_echo_back == 1);
    EXPECT(strstr(CONF->data, "\nnetwork 486f6d65 " PASS_HEX "\n") != NULL);
    /* Typed as on any line of the terminal: a key taken back, the line begun again, the end of what is typed. */
    fresh();
    g_terminal = true;
    g_typed = "wrong\x7f\x7f\x7f\x7f\x7f\x7f" "correct-horsx\x08" "e\n";
    EXPECT(run("join", "Home") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0);
    fresh();
    g_terminal = true;
    g_typed = "not this one\x15" "correct-horse\x04";
    EXPECT(run("join", "Home") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0);
    fresh();
    g_terminal = true;   /* one too many, and one taken back: the longest */
    g_typed = "0123456789012345678901234567890123456789012345678901234567890123\x7f\n";
    EXPECT(run("join", "Home") == 0 && strlen(g_cmds) == 5 + 8 + 1 + 126 + 1);
    /* Ctrl-C at the prompt gives it up: nothing is asked of the kernel, nothing kept, nothing said of lengths,
     * and the terminal is as it was (run3 looks), which a signal that ended the program here would not leave. */
    fresh();
    g_terminal = true;
    g_typed = "correct-ho\x03rse\n";
    EXPECT(run("join", "Home") == 1 && g_cmds[0] == '\0' && strcmp(g_err, "Passphrase for Home: \n") == 0);
    EXPECT(!CONF->there && g_echo_off == 1 && g_echo_back == 1 && g_typed[g_typed_at] == 'r');
    g_typed = "\x1c";
    EXPECT(run("join", "Home") == 1 && g_cmds[0] == '\0' && g_echo_back == 1);
    /* With two adapters, the network is the one the first adapter hears: the kernel joins with that one. */
    fresh();
    g_terminal = true;
    g_typed = "never-read\n";
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:01 11 -80 open join 3 43616665\n"
              "wlan1 02:00:00:00:00:09 idle scans=0 error=0\n"
              "bss 00:1d:7e:aa:bb:09 1 -40 wpa2 join 0 43616665\n"
              "bss 00:1d:7e:aa:bb:02 36 -48 wpa2 join 0 486f6d65\n";
    EXPECT(run("join", "Cafe") == 0 && strcmp(g_cmds, "join 43616665\n") == 0 && g_typed_at == 0);
    EXPECT(run3("join", "Home", "correct-horse") == 1 && strcmp(g_cmds, "scan\n") == 0 &&
           strcmp(g_err, "wifi: Home: no such network is in range\n") == 0);
    /* From a pipe: read the same way, with no terminal to change. */
    fresh();
    g_typed = "correct-horse";
    EXPECT(run("join", "Home") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0 && g_echo_off == 0);
    /* What is no passphrase is not sent: too short, too long, none. */
    g_terminal = true;
    fresh();
    g_terminal = true;
    g_typed = "short\n";
    EXPECT(run("join", "Home") == 1 && g_cmds[0] == '\0' && strstr(g_err, "a passphrase has 8 to 63 characters") != NULL &&
           !CONF->there && g_echo_back == 1);
    g_typed = "0123456789012345678901234567890123456789012345678901234567890123\n";
    EXPECT(run("join", "Home") == 1 && g_cmds[0] == '\0' && strstr(g_err, "8 to 63") != NULL);
    g_typed = "\n";
    EXPECT(run("join", "Home") == 1 && g_cmds[0] == '\0' && strcmp(g_err, "Passphrase for Home: \n") == 0);
    g_typed = "012345678901234567890123456789012345678901234567890123456789012\n";   /* 63: the longest */
    EXPECT(run("join", "Home") == 0 && strlen(g_cmds) == 5 + 8 + 1 + 126 + 1);
    EXPECT(run3("join", "Home", "short") == 2 && run3("join", "Home", g_typed) == 2 && g_opens == 0);
    EXPECT(run("join", "123456789012345678901234567890123") == 2 && run("join", "") == 2 && g_opens == 0);

    /* A network that was not heard is listened for first; one that is still not there is said so. */
    fresh();
    g_state = ADAPTER;
    g_state_after = HEARD;
    EXPECT(run("join", "Cafe") == 0 && strcmp(g_cmds, "scan\njoin 43616665\n") == 0);
    fresh();
    EXPECT(run("join", "Elsewhere") == 1 && strcmp(g_cmds, "scan\n") == 0 &&
           strcmp(g_err, "wifi: Elsewhere: no such network is in range\n") == 0 && !CONF->there);
    g_scan_rc = -ENOENT;
    EXPECT(run("join", "Elsewhere") == 1 && strstr(g_err, "firmware file is not in /lib/firmware") != NULL && g_joins == 0);
    g_scan_rc = 0;
    /* One this version cannot join; no adapter. */
    EXPECT(run("join", "New") == 1 && g_cmds[0] == '\0' && strcmp(g_err, "wifi: New: this version cannot join it\n") == 0);
    g_state = "";
    g_scan_rc = -ENODEV;
    EXPECT(run("join", "Cafe") == 1 && strcmp(g_err, "wifi: no Wi-Fi adapter\n") == 0 && g_joins == 0);
    /* Of two access points of a name the one that can be joined counts, the stronger first. */
    fresh();
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:05 6 -40 wpa3 nojoin 0 486f6d65\n" "bss 00:1d:7e:aa:bb:02 36 -70 open join 0 486f6d65\n"
              "bss 00:1d:7e:aa:bb:03 36 -60 wpa2 join 0 486f6d65\n";
    EXPECT(run3("join", "Home", "correct-horse") == 0 && strcmp(g_cmds, "join 486f6d65 " PASS_HEX "\n") == 0);

    /* What the kernel says of a join that failed, in words; nothing is kept of it. */
    static const struct { long rc; const char *words; } refused[] = {
        { -EKEYREJECTED, "wifi: Home: the passphrase is not the network's\n" },
        { -ETIMEDOUT, "wifi: Home: the access point does not answer\n" },
        { -ECONNREFUSED, "wifi: Home: the access point refuses the station\n" },
        { -ENOTSUP, "wifi: Home: this version cannot join it\n" },
        { -ENOKEY, "wifi: Home: the network wants a passphrase\n" },
        { -EBUSY, "wifi: Home: the adapter is busy; try again in a moment\n" },
        { -ENOENT, "wifi: Home: no such network is in range\n" },
    };
    for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        fresh();
        g_join_rc[0] = refused[i].rc;
        EXPECT(run3("join", "Home", "correct-horse") == 1 && strcmp(g_err, refused[i].words) == 0 && g_out[0] == '\0' &&
               !CONF->there && !SVC->there);
    }
    fresh();
    g_join_rc[0] = -EIO;
    EXPECT(run3("join", "Home", "correct-horse") == 1 && strncmp(g_err, "wifi: Home: ", 12) == 0 && strlen(g_err) > 14);

    /* Sixteen are kept; the seventeenth takes the place of the one joined longest ago. */
    fresh();
    char state[2048] = ADAPTER;
    for (unsigned i = 0; i < 17; i++)
        sprintf(state + strlen(state), "bss 00:1d:7e:aa:bb:%02x 1 -50 open join 0 4e%02x\n", i, 0x41 + i);
    g_state = state;
    for (unsigned i = 0; i < 17; i++) {
        char name[3] = { 'N', (char)('A' + i), '\0' };
        EXPECT(run("join", name) == 0);
    }
    unsigned kept = 0;
    for (const char *at = CONF->data; (at = strstr(at, "network ")) != NULL; at++)
        kept++;
    EXPECT(kept == 16 && strstr(CONF->data, "\nnetwork 4e51 -\nnetwork 4e50 -\n") != NULL &&
           strstr(CONF->data, "network 4e41 ") == NULL && strstr(CONF->data, "network 4e42 -\n") != NULL);
    /* A file that cannot be written: joined all the same, and said. No image's service: none is made up. */
    fresh();
    g_fs[1].open_rc = -EROFS;
    file_set(&g_fs[2], NULL);
    EXPECT(run("join", "Cafe") == 0 && strncmp(g_err, "wifi: /etc/wifi.conf: ", 22) == 0 && !CONF->there && !SVC->there);
    g_fs[1].open_rc = 0;
    EXPECT(run("join", "Cafe") == 0 && CONF->there && !SVC->there && strcmp(g_out, "wifi: joined Cafe\n") == 0);
}

/* Leaving, forgetting, and the file as people may have left it. */
static void test_leave_forget(void)
{
    fresh();
    EXPECT(run("leave", NULL) == 0 && strcmp(g_cmds, "leave\n") == 0 && g_out[0] == '\0' && g_err[0] == '\0');
    g_leave_rc = -ENODEV;
    EXPECT(run("leave", NULL) == 1 && strcmp(g_err, "wifi: no Wi-Fi adapter\n") == 0);
    g_leave_rc = -EIO;
    EXPECT(run("leave", NULL) == 1 && strncmp(g_err, "wifi: leave: ", 13) == 0);
    g_leave_rc = 0;
    /* Forgetting needs no adapter; the others stay in their order. */
    file_set(CONF, "# mine\nnetwork 43616665 -\nnetwork 486f6d65 " PASS_HEX "\nnetwork 4e6577 -\n");
    EXPECT(run("forget", "Home") == 0 && g_opens == 0 && strstr(CONF->data, "486f6d65") == NULL &&
           strstr(CONF->data, "\nnetwork 43616665 -\nnetwork 4e6577 -\n") != NULL && CONF->mode == 0600);
    EXPECT(run("forget", "Home") == 1 && strcmp(g_err, "wifi: no such network is kept\n") == 0);
    EXPECT(run("forget", "New") == 0 && run("forget", "Cafe") == 0 && strstr(CONF->data, "\nnetwork ") == NULL);
    EXPECT(run("forget", "Cafe") == 1);
    /* Lines that are no network's are passed over: a comment, a word, a name or a passphrase that is none. */
    file_set(CONF, "network\nnetwork zz -\nnetwork 43616665 1234\nnet 43616665 -\n\nnetwork 486f6d65 " PASS_HEX " more\n"
                   "network 4142434445464748494a4b4c4d4e4f505152535455565758595a303132333435aa -\n");
    EXPECT(run("forget", "Cafe") == 1 && run("forget", "Home") == 0 && strstr(CONF->data, "\nnetwork ") == NULL);
}

/* At a start: the first kept network that is in range, and silence where there is nothing to do. */
static void test_up(void)
{
    fresh();
    /* Nothing kept: the adapter is not even looked for. */
    EXPECT(run("up", NULL) == 0 && g_opens == 0 && g_out[0] == '\0' && g_err[0] == '\0');
    file_set(CONF, "network 4f6666696365 " PASS_HEX "\nnetwork 486f6d65 " PASS_HEX "\nnetwork 43616665 -\n");
    /* No Wi-Fi in the kernel, or no adapter: nothing, and no failure of a start. */
    g_open_rc = -ENOENT;
    EXPECT(run("up", NULL) == 0 && g_err[0] == '\0');
    g_open_rc = 0;
    g_state = "";
    g_scan_rc = -ENODEV;
    EXPECT(run("up", NULL) == 0 && g_err[0] == '\0' && g_joins == 0);
    g_scan_rc = 0;
    /* The first that is heard is joined: Office is not there, Home is. */
    g_state = ADAPTER;
    g_state_after = HEARD;
    EXPECT(run("up", NULL) == 0 && strcmp(g_cmds, "scan\njoin 486f6d65 " PASS_HEX "\n") == 0 &&
           strcmp(g_out, "wifi: joined Home\n") == 0 && g_err[0] == '\0');
    /* One that does not take the station is said, and the next is tried. */
    g_state = ADAPTER;
    g_join_rc[0] = -EKEYREJECTED;
    EXPECT(run("up", NULL) == 0 && strcmp(g_cmds, "scan\njoin 486f6d65 " PASS_HEX "\njoin 43616665\n") == 0 &&
           strcmp(g_err, "wifi: Home: the passphrase is not the network's\n") == 0 && strcmp(g_out, "wifi: joined Cafe\n") == 0);
    /* None takes it: looked for three times in all. */
    g_join_rc[0] = g_join_rc[1] = g_join_rc[2] = g_join_rc[3] = -ETIMEDOUT;
    EXPECT(run("up", NULL) == 1 && g_scans == 3 && g_joins == 6 && g_out[0] == '\0');
    memset(g_join_rc, 0, sizeof(g_join_rc));
    /* None in range: said once, after three looks. */
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:05 6 -61 wpa3 nojoin 0 4e6577\n";
    g_state_after = NULL;
    EXPECT(run("up", NULL) == 1 && g_scans == 3 && g_joins == 0 &&
           strcmp(g_err, "wifi: none of the kept networks is in range\n") == 0);
    /* A kept open network whose name now wants a passphrase, or the other way round, is not the kept one. */
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:01 11 -80 wpa2 join 3 43616665\n" "bss 00:1d:7e:aa:bb:02 36 -48 open join 0 486f6d65\n";
    EXPECT(run("up", NULL) == 1 && g_joins == 0);
    /* The adapter's firmware file is missing: said, and not tried again. */
    g_scan_rc = -ENOENT;
    EXPECT(run("up", NULL) == 1 && g_scans == 1 && strstr(g_err, "firmware file is not in /lib/firmware") != NULL);
    g_scan_rc = 0;
    g_open_rc = -EACCES;
    EXPECT(run("up", NULL) == 1 && strncmp(g_err, "wifi: /dev/net/wlan: ", 21) == 0);
    g_open_rc = 0;
    fresh();
}

static const struct host_test tests[] = {
    { "wifi: the table", test_table },
    { "wifi: names", test_names },
    { "wifi: states", test_states },
    { "wifi: refusals", test_refusals },
    { "wifi: joining", test_join },
    { "wifi: leaving and forgetting", test_leave_forget },
    { "wifi: at a start", test_up },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
