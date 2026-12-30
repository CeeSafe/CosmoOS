/*
 * test_wifi.c - The wifi command (userland/system/wifi.cee; docs/userland/design.md, "wifi") run whole on the host,
 * /dev/net/wlan the test's: what it prints of each state the kernel can tell, what it says of each refusal, and how it
 * ends.
 */

#include "harness.h"

#include <cosmo/syscall.h>
#include <kernel/errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cosmo_program_main(int argc, char **argv);

static char g_out[8192], g_err[1024], g_cmd[64];
static const char *g_state = "";
static long g_open_rc, g_scan_rc, g_read_rc;
static unsigned g_opens, g_closes, g_reads, g_scans;

long cosmo_open(const char *path, int flags, unsigned mode)
{
    (void)mode;
    EXPECT(strcmp(path, "/dev/net/wlan") == 0 && flags == COSMO_O_RDWR);
    g_opens++;
    return g_open_rc != 0 ? g_open_rc : 7;
}
long cosmo_read(int h, void *buf, size_t len)
{
    EXPECT(h == 7 && len >= 8192);   /* the state is read whole */
    g_reads++;
    if (g_read_rc != 0)
        return g_read_rc;
    memcpy(buf, g_state, strlen(g_state));
    return (long)strlen(g_state);
}
long cosmo_write(int h, const void *buf, size_t len)
{
    if (h != 7) {
        EXPECT(h == 1 || h == 2);
        strncat(h == 1 ? g_out : g_err, buf, len);
        return (long)len;
    }
    EXPECT(g_reads == 0 && len < sizeof(g_cmd));   /* the scan comes before the state is read */
    memcpy(g_cmd, buf, len);
    g_cmd[len] = '\0';
    g_scans++;
    return g_scan_rc != 0 ? g_scan_rc : (long)len;
}
long cosmo_close(int h) { EXPECT(h == 7); g_closes++; return 0; }

static int run(const char *arg, const char *also)
{
    char name[] = "wifi", a[32] = "", b[32] = "";
    char *argv[4] = { name, a, b, NULL };
    int argc = 1;
    if (arg != NULL)
        strcpy(a, arg), argc = 2;
    if (also != NULL)
        strcpy(b, also), argc = 3;
    g_out[0] = g_err[0] = g_cmd[0] = '\0';
    g_opens = g_closes = g_reads = g_scans = 0;
    int rc = cosmo_program_main(argc, argv);
    EXPECT(g_opens == g_closes + (g_open_rc != 0 ? 1 : 0));
    return rc;
}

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
    /* An adapter that has joined a network: the line that says so is no adapter. */
    g_state = ADAPTER "bss 00:1d:7e:aa:bb:01 11 -80 open join 3 43616665\n"
              "link wlan0 joined 00:1d:7e:aa:bb:01 11 -80 error=0 rx=120 tx=98 dropped=0 43616665\n";
    EXPECT(run(NULL, NULL) == 0 && g_err[0] == '\0');
    EXPECT(strcmp(g_out, "wlan0  3c:a9:f4:00:11:22\n"
                         "NETWORK                           SIGNAL    CHANNEL  SECURITY\n"
                         "Cafe                              -80 dBm        11  none\n") == 0);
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
    EXPECT(run("join", NULL) == 2 && strcmp(g_err, "wifi: usage: wifi [scan]\n") == 0 && g_opens == 0);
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

static const struct host_test tests[] = {
    { "wifi: the table", test_table },
    { "wifi: names", test_names },
    { "wifi: states", test_states },
    { "wifi: refusals", test_refusals },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
