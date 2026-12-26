/*
 * test_metadata.c - What a cloud tells its machine
 * (userland/system/metadata.cee), from a cloud of the test's: each request is
 * held to what the service of that name wants, and each answer comes whole, in
 * chunks or to the connection's end.
 *
 *   clouds   which machines are asked for theirs
 *   amazon, google, digitalocean, openstack   every setting; what is not there
 *   answers  forms of an answer, damaged ones, ones too long
 *   cut      each answer cut at each byte: never more than came is read (ASan:
 *            the reply is an allocation of its size)
 */

#include "harness.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int32_t metadata_cloud(const char *maker, const char *product);
const char *metadata_cloud_name(int32_t cloud);
bool metadata_whole(const uint8_t *reply, size_t length);
int32_t metadata_start(int32_t cloud, int64_t (*exchange)(void *, const uint8_t *, size_t, uint8_t *, size_t), void *ctx, uint8_t *scratch, size_t room);
int64_t metadata_text(int32_t what, uint8_t *out, size_t room);
int64_t metadata_keys(uint8_t *out, size_t room, uint8_t *scratch, size_t space, uint32_t *passing);

enum { NOWHERE, AMAZON, GOOGLE, DIGITALOCEAN, OPENSTACK };
enum { ID, HOSTNAME, USER_DATA };

/* ---- the cloud ---- */

struct page { const char *path, *body; };

#define KEY1 "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIone me@one"
#define KEY2 "ssh-rsa AAAAB3NzaC1yc2EAAAADAQABtwo two"
#define KEY3 "ecdsa-sha2-nistp256 AAAAE2VjZHNhthree"

static const struct page g_amazon[] = {
    { "/latest/meta-data/instance-id", "i-0123456789abcdef0" },
    { "/latest/meta-data/local-hostname", "ip-10-0-0-5.ec2.internal" },
    { "/latest/user-data", "#cloud-config\nhostname: chosen\n" },
    { "/latest/meta-data/public-keys/", "0=first key\n2=third" },
    { "/latest/meta-data/public-keys/0/openssh-key", KEY1 "\n" },
    { "/latest/meta-data/public-keys/2/openssh-key", KEY2 },
    { NULL, NULL },
};
static const struct page g_google[] = {
    { "/computeMetadata/v1/instance/id", "4520031799277581759" },
    { "/computeMetadata/v1/instance/hostname", "web-1.c.project-7.internal" },
    { "/computeMetadata/v1/instance/attributes/user-data", "#!/bin/sh\n" },
    { "/computeMetadata/v1/instance/attributes/ssh-keys",
      "me:" KEY1 "\n\nno key here\nroot:" KEY2 "\r\n"
      "you:ssh-rsa AAAAgone google-ssh {\"userName\":\"you@example.com\",\"expireOn\":\"2026-12-04T20:12:00+0000\"}\n" },
    { "/computeMetadata/v1/project/attributes/ssh-keys", "all:" KEY3 },
    { NULL, NULL },
};
static const struct page g_google_alone[] = {
    { "/computeMetadata/v1/instance/attributes/ssh-keys", "me:" KEY1 },
    { "/computeMetadata/v1/instance/attributes/block-project-ssh-keys", "TRUE" },
    { "/computeMetadata/v1/project/attributes/ssh-keys", "all:" KEY3 },
    { NULL, NULL },
};
static const struct page g_ocean[] = {
    { "/metadata/v1/id", "2756294" },
    { "/metadata/v1/hostname", "droplet" },
    { "/metadata/v1/public-keys", KEY1 "\n" KEY3 "\n# a comment\n" },
    { NULL, NULL },
};

static const struct page *g_pages;
static int g_cloud;
static const char *g_token;    /* what a PUT gets, NULL for a service without */
static int g_form;             /* 0 a length, 1 chunks, 2 to the end */
static const char *g_raw;      /* this and nothing else is answered */
static size_t g_raw_len, g_cut = SIZE_MAX;
static unsigned g_asked;

static bool line_is(const char *request, const char *line)
{
    char want[600];
    snprintf(want, sizeof(want), "\r\n%s\r\n", line);
    return strstr(request, want) != NULL;
}

static int64_t cloud(void *ctx, const uint8_t *request, size_t length, uint8_t *reply, size_t room)
{
    char q[1024], path[512], method[8], answer[4096], header[600];
    EXPECT(ctx == &g_cloud && length < sizeof(q));
    memcpy(q, request, length);
    q[length] = '\0';
    g_asked++;
    EXPECT(length > 4 && strcmp(q + length - 4, "\r\n\r\n") == 0);
    EXPECT(sscanf(q, "%7s %511s HTTP/1.1\r\n", method, path) == 2);
    EXPECT(line_is(q, "Connection: close"));
    EXPECT(line_is(q, g_cloud == GOOGLE ? "Host: metadata.google.internal" : "Host: 169.254.169.254"));
    EXPECT((strstr(q, "Metadata-Flavor: Google\r\n") != NULL) == (g_cloud == GOOGLE));
    const char *body = NULL;
    unsigned status = 404;
    if (strcmp(method, "PUT") == 0) {
        EXPECT(g_cloud == AMAZON && strcmp(path, "/latest/api/token") == 0);
        EXPECT(line_is(q, "X-aws-ec2-metadata-token-ttl-seconds: 300") && line_is(q, "Content-Length: 0"));
        body = g_token;
    } else {
        EXPECT(strcmp(method, "GET") == 0);
        snprintf(header, sizeof(header), "X-aws-ec2-metadata-token: %s", g_token ? g_token : "");
        if (g_cloud == AMAZON && !line_is(q, header))
            status = 401;
        else if (g_cloud != AMAZON)
            EXPECT(strstr(q, "token") == NULL);
        for (const struct page *p = g_pages; status != 401 && p->path != NULL; p++)
            if (strcmp(p->path, path) == 0)
                body = p->body;
    }
    if (body != NULL)
        status = 200;
    else
        body = "<html>nothing</html>";
    int n = snprintf(answer, sizeof(answer), "HTTP/1.1 %u Whatever\r\nServer: test\r\n%s", status,
                     g_cloud == GOOGLE ? "metadata-flavor:  Google \r\n" : "");
    size_t len = strlen(body), at = (size_t)n;
    if (g_form == 0) {
        at += (size_t)snprintf(answer + at, sizeof(answer) - at, "content-LENGTH: %zu\r\n\r\n%s", len, body);
    } else if (g_form == 1) {
        at += (size_t)snprintf(answer + at, sizeof(answer) - at, "Transfer-Encoding: chunked\r\n\r\n");
        for (size_t i = 0; i < len; i += 7)
            at += (size_t)snprintf(answer + at, sizeof(answer) - at, "%zX;x=y\r\n%.7s\r\n", len - i < 7 ? len - i : 7, body + i);
        at += (size_t)snprintf(answer + at, sizeof(answer) - at, "0\r\n\r\n");
    } else {
        at += (size_t)snprintf(answer + at, sizeof(answer) - at, "\r\n%s", body);
    }
    if (g_raw != NULL) {
        memcpy(answer, g_raw, g_raw_len);
        at = g_raw_len;
    }
    /* A reader that stops when the answer is whole stops at its end, not before. */
    if (g_raw == NULL && g_form != 2)
        for (size_t i = 0; i <= at; i++)
            EXPECT(metadata_whole((const uint8_t *)answer, i) == (i == at));
    if (at > g_cut)
        at = g_cut;
    if (at > room)
        at = room;
    memcpy(reply, answer, at);
    return (int64_t)at;
}

static uint8_t g_scratch[8192];
static int32_t begin(int which, const struct page *pages, const char *token)
{
    g_cloud = which;
    g_pages = pages;
    g_token = token;
    return metadata_start(which, cloud, &g_cloud, g_scratch, sizeof(g_scratch));
}

static bool text_is(int what, const char *want)
{
    char out[4096];
    int64_t n = metadata_text(what, (uint8_t *)out, sizeof(out) - 1);
    if (want == NULL)
        return n == -ENOENT;
    if (n < 0)
        return false;
    out[n] = '\0';
    return strcmp(out, want) == 0;
}
static bool keys_are(const char *want, uint32_t passing)
{
    char out[4096];
    uint32_t left = 99;
    int64_t n = metadata_keys((uint8_t *)out, sizeof(out) - 1, g_scratch, sizeof(g_scratch), &left);
    if (n < 0)
        return false;
    out[n] = '\0';
    if (strcmp(out, want) != 0)
        printf("keys: '%s'\n", out);
    return strcmp(out, want) == 0 && left == passing;
}

/* ---- the tests ---- */

static void test_clouds(void)
{
    EXPECT(metadata_cloud("Amazon EC2", "m7g.large") == AMAZON);
    EXPECT(metadata_cloud("Google", "Google Compute Engine") == GOOGLE);
    EXPECT(metadata_cloud("DigitalOcean", "Droplet") == DIGITALOCEAN);
    EXPECT(metadata_cloud("OpenStack Foundation", "OpenStack Nova") == OPENSTACK);
    EXPECT(metadata_cloud("RDO", "OpenStack Compute") == OPENSTACK);
    static const char *const others[][2] = { { "QEMU", "Standard PC (Q35 + ICH9, 2009)" }, { "", "" }, { "Google", "Chromebook" },
                                             { "Amazon EC2 ", "x" }, { "Amazon", "Amazon EC2" }, { "Dell Inc.", "DigitalOcean" } };
    for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++)
        EXPECT(metadata_cloud(others[i][0], others[i][1]) == NOWHERE);
    EXPECT(strcmp(metadata_cloud_name(AMAZON), "Amazon EC2") == 0 && strcmp(metadata_cloud_name(OPENSTACK), "OpenStack") == 0);
}

static void test_amazon(void)
{
    for (g_form = 0; g_form < 3; g_form++) {
        EXPECT(begin(AMAZON, g_amazon, "AQAEAtoken==") == 0);
        EXPECT(text_is(ID, "i-0123456789abcdef0") && text_is(HOSTNAME, "ip-10-0-0-5.ec2.internal"));
        EXPECT(text_is(USER_DATA, "#cloud-config\nhostname: chosen\n"));
        EXPECT(keys_are(KEY1 "\n" KEY2 "\n", 0));
    }
    g_form = 0;
    static const struct page none[] = { { NULL, NULL } };
    EXPECT(begin(AMAZON, none, "t") == 0);
    EXPECT(text_is(USER_DATA, NULL) && keys_are("", 0));
    /* Its token is a header of ours, so it must be one word, and it must be there. */
    static char longer[258];
    memset(longer, 'x', 257);
    EXPECT(begin(AMAZON, g_amazon, NULL) == -ENOENT && begin(AMAZON, g_amazon, "") == -EIO);
    EXPECT(begin(AMAZON, g_amazon, "a\r\nX-Evil: 1") == -EIO && begin(AMAZON, g_amazon, "a b") == -EIO);
    EXPECT(begin(AMAZON, g_amazon, longer) == -EIO && begin(AMAZON, g_amazon, longer + 1) == 0 && text_is(ID, "i-0123456789abcdef0"));
}

static void test_google(void)
{
    for (g_form = 0; g_form < 3; g_form++) {
        EXPECT(begin(GOOGLE, g_google, NULL) == 0);
        EXPECT(text_is(ID, "4520031799277581759") && text_is(HOSTNAME, "web-1.c.project-7.internal") && text_is(USER_DATA, "#!/bin/sh\n"));
        EXPECT(keys_are(KEY1 "\n" KEY2 "\n" KEY3 "\n", 1));   /* the one that ends in December is left out */
    }
    g_form = 0;
    EXPECT(begin(GOOGLE, g_google_alone, NULL) == 0 && keys_are(KEY1 "\n", 0));
    EXPECT(text_is(ID, NULL));
    /* An answer that does not say that it is Google's is someone else's. */
    static const char other[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", fake[] = "HTTP/1.1 200 OK\r\nMetadata-Flavor: Goggle\r\nContent-Length: 2\r\n\r\nhi";
    uint8_t out[512];
    g_raw = other, g_raw_len = sizeof(other) - 1;
    EXPECT(metadata_text(ID, out, sizeof(out)) == -EIO);
    g_raw = fake, g_raw_len = sizeof(fake) - 1;
    EXPECT(metadata_text(ID, out, sizeof(out)) == -EIO);
    g_raw = NULL;
}

static void test_others(void)
{
    EXPECT(begin(DIGITALOCEAN, g_ocean, NULL) == 0);
    EXPECT(text_is(ID, "2756294") && text_is(HOSTNAME, "droplet") && text_is(USER_DATA, NULL));
    EXPECT(keys_are(KEY1 "\n" KEY3 "\n", 0));
    g_asked = 0;
    EXPECT(begin(OPENSTACK, g_amazon, NULL) == 0 && g_asked == 0);   /* no token is asked for */
    EXPECT(text_is(ID, "i-0123456789abcdef0") && keys_are(KEY1 "\n" KEY2 "\n", 0));
}

static int64_t raw(const char *answer, size_t len, size_t room)
{
    uint8_t *out = malloc(room);
    g_raw = answer, g_raw_len = len;
    int64_t n = metadata_text(ID, out, room);
    g_raw = NULL;
    if (n > 0)
        memcpy(g_scratch, out, (size_t)n);
    free(out);
    return n;
}
#define RAW(s, room) raw(s, sizeof(s) - 1, room)

static void test_answers(void)
{
    begin(OPENSTACK, g_amazon, NULL);
    EXPECT(RAW("HTTP/1.0 200 OK\n\nbare\nlines", 100) == 10 && memcmp(g_scratch, "bare\nlines", 10) == 0);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabcdef", 100) == 3);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", 100) == 0);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked \r\n\r\n3\r\nabc\r\n0A\r\n0123456789\r\n0\r\n\r\n", 200) == 13);
    EXPECT(memcmp(g_scratch, "abc0123456789", 13) == 0);
    EXPECT(RAW("", 100) == -EIO && RAW("HTTP/1.1 200 OK\r\n", 100) == -EIO && RAW("220 mail ESMTP ready\r\n\r\n", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 200\r\n\r\n", 100) == 0 && RAW("HTTP/1.1 2x0 \r\n\r\n", 100) == -EIO && RAW("HTTP/2 200 OK of\r\n\r\n", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 500 no\r\n\r\n", 100) == -EIO && RAW("HTTP/1.1 301 there\r\nLocation: http://x/\r\n\r\n", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 404 no\r\n\r\n", 100) == -ENOENT);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nContent-Length: 30\r\n\r\nshort", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999999\r\n\r\nshort", 200) == -EIO);
    /* A chunk's own bytes that look like the end of them all, at every place where a read may stop. */
    static const char in_chunk[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                   "19\r\nhostname: web0\r\n\r\nusers: \r\n0;last\r\nA-trailer: 0\r\n\r\n";
    for (size_t n = 0; n < sizeof(in_chunk); n++)
        EXPECT(metadata_whole((const uint8_t *)in_chunk, n) == (n == sizeof(in_chunk) - 1));
    EXPECT(RAW("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nabc", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nabc\r\n0\r\n\r\n", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFF\r\nabc\r\n0\r\n\r\n", 100) == -EIO);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n", 100) == -EIO);
    /* An answer that fills its room may have been longer. */
    static const char big[] = "HTTP/1.1 200 OK\r\n\r\n0123456789012345678901234567890123456789";
    EXPECT(RAW(big, sizeof(big) - 1) == -EFBIG && RAW(big, sizeof(big)) == 40);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nContent-Length: 90\r\n\r\n0123456789", 49) == -EFBIG);
    EXPECT(RAW("HTTP/1.1 200 OK\r\nX: 0123456789", 20) == -EFBIG);
    uint8_t few[60];
    uint32_t left;
    EXPECT(metadata_keys(few, sizeof(few), g_scratch, sizeof(g_scratch), &left) == -EFBIG);   /* one of the two fits */
}

static void test_cut(void)
{
    for (int form = 0; form < 3; form++)
        for (int which = AMAZON; which <= OPENSTACK; which++)
            for (size_t room = 1; room < 700; room++) {
                uint8_t *out = malloc(room), *tmp = malloc(room);
                uint32_t left;
                g_form = form;
                g_cloud = which;
                g_pages = which == GOOGLE ? g_google : which == DIGITALOCEAN ? g_ocean : g_amazon;
                g_token = which == AMAZON ? "tok" : NULL;
                int64_t rc = metadata_start(which, cloud, &g_cloud, tmp, room);
                EXPECT(rc <= 0);
                for (int what = ID; what <= USER_DATA; what++)
                    EXPECT(metadata_text(what, out, room) <= (int64_t)room);
                EXPECT(metadata_keys(out, room, tmp, room, &left) <= (int64_t)room);
                g_cut = room;   /* the connection ends early */
                for (int what = ID; what <= USER_DATA; what++)
                    EXPECT(metadata_text(what, g_scratch, sizeof(g_scratch)) <= (int64_t)room);
                g_cut = SIZE_MAX;
                free(out), free(tmp);
            }
    g_form = 0;
}

int main(void)
{
    static const struct host_test tests[] = {
        { "clouds", test_clouds }, { "amazon", test_amazon }, { "google", test_google },
        { "others", test_others }, { "answers", test_answers }, { "cut", test_cut },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
