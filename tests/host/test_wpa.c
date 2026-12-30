/*
 * test_wpa.c - WPA2's handshake and CCMP (kernel-services/network/wpa.cee) on the host under ASan/UBSan.
 *
 * Three kinds of evidence, none of them this tree's own arithmetic: the standard's vectors (IEEE 802.11-2020 J.3 for
 * the PRF, J.6.4 for CCMP, typed here); a whole handshake and frames of every header shape as Python's hashlib, hmac
 * and OpenSSL's AES make them (wpa_vectors.h, written by wpa_vectors.py); and what must be refused: every frame cut
 * at every length, every bit of a checked frame changed.
 */

#include "harness.h"
#include "wpa_vectors.h"

#include <kernel/aes.h>
#include <kernel/net/wpa.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t unhex(uint8_t *out, const char *hex)
{
    size_t n = strlen(hex) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

/* A vector's bytes in memory of exactly their size, so that a read past them is the sanitizer's to report. */
static uint8_t *bytes_of(const char *hex, size_t *n)
{
    *n = strlen(hex) / 2;
    uint8_t *p = malloc(*n == 0 ? 1 : *n);
    unhex(p, hex);
    return p;
}

static bool is_hex(const uint8_t *got, size_t n, const char *hex)
{
    size_t want_n;
    uint8_t *want = bytes_of(hex, &want_n);
    bool same = want_n == n && memcmp(got, want, n) == 0;
    free(want);
    return same;
}

static uint8_t g_pmk[32], g_aa[6], g_spa[6], g_anonce[32], g_snonce[32], g_rsn[64], g_kck[16], g_kek[16], g_tk[16];
static size_t g_rsn_len;

static void vectors(void)
{
    unhex(g_pmk, V_PMK);
    unhex(g_aa, V_AA);
    unhex(g_spa, V_SPA);
    unhex(g_anonce, V_ANONCE);
    unhex(g_snonce, V_SNONCE);
    g_rsn_len = unhex(g_rsn, V_RSN);
    unhex(g_kck, V_KCK);
    unhex(g_kek, V_KEK);
    unhex(g_tk, V_TK);
}

/* IEEE 802.11-2020 J.3: the PRF's test vectors, which are RFC 2202's keys with the label "prefix". */
static void test_prf(void)
{
    uint8_t key[20], out[64];
    memset(key, 0x0b, 20);
    wpa_prf(key, 20, (const uint8_t *)"prefix", 6, (const uint8_t *)"Hi There", 8, out, 64);
    EXPECT(is_hex(out, 64,
                  "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee"
                  "75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a"));
    wpa_prf((const uint8_t *)"Jefe", 4, (const uint8_t *)"prefix", 6, (const uint8_t *)"what do ya want for nothing?", 28, out, 64);
    EXPECT(is_hex(out, 64,
                  "51f4de5b33f249adf81aeb713a3c20f4fe631446fabdfa58244759ae58ef9009"
                  "a99abf4eac2ca5fa87e692c440eb40023e7babb206d61de7b92f41529092b8fc"));
    /* Any length: a shorter output is the longer one's beginning, and nothing is written past it. */
    for (size_t n = 0; n <= 64; n++) {
        uint8_t part[66];
        memset(part, 0xee, sizeof(part));
        wpa_prf((const uint8_t *)"Jefe", 4, (const uint8_t *)"prefix", 6, (const uint8_t *)"what do ya want for nothing?", 28, part + 1, n);
        EXPECT(part[0] == 0xee && part[1 + n] == 0xee && memcmp(part + 1, out, n) == 0);
    }
}

/* The pairwise keys, and that it does not matter which side is given first: the standard orders them. */
static void test_ptk(void)
{
    vectors();
    struct wpa_ptk ptk;
    wpa_ptk_derive(g_pmk, g_aa, g_spa, g_anonce, g_snonce, &ptk);
    EXPECT(memcmp(ptk.kck, g_kck, 16) == 0 && memcmp(ptk.kek, g_kek, 16) == 0 && memcmp(ptk.tk, g_tk, 16) == 0);
    struct wpa_ptk other;
    wpa_ptk_derive(g_pmk, g_spa, g_aa, g_snonce, g_anonce, &other);
    EXPECT(memcmp(&ptk, &other, sizeof(ptk)) == 0);
    /* Another number, other keys. */
    g_snonce[31] ^= 1;
    wpa_ptk_derive(g_pmk, g_aa, g_spa, g_anonce, g_snonce, &other);
    EXPECT(memcmp(ptk.kck, other.kck, 16) != 0 && memcmp(ptk.tk, other.tk, 16) != 0);
}

/* The four messages and the group key's two, as an access point and a station written in Python exchange them:
 * what the station must read from the access point's, and that it writes its own byte for byte. */
static void test_handshake(void)
{
    vectors();
    size_t n1, n3, ng;
    uint8_t *m1 = bytes_of(V_MSG1, &n1), *m3 = bytes_of(V_MSG3, &n3), *g1 = bytes_of(V_GROUP1, &ng);
    struct wpa_key k;
    uint8_t out[256];

    /* 1: the access point's number, unchecked. */
    EXPECT(wpa_key_parse(m1, (uint32_t)n1, &k));
    EXPECT(k.version == 2 && k.pairwise && k.ack && !k.mic && !k.install && !k.secure && !k.encrypted && !k.error && !k.request);
    EXPECT(k.key_len == 16 && k.replay == 1 && memcmp(k.nonce, g_anonce, 32) == 0 && k.total == n1 && k.data_at == 99 && k.data_len == 22);

    /* 2: the station's number and the RSN element it asked to join with, checked. */
    struct wpa_ptk ptk;
    wpa_ptk_derive(g_pmk, g_aa, g_spa, k.nonce, g_snonce, &ptk);
    uint32_t n = wpa_key_build(ptk.kck, 0x0108, k.replay, g_snonce, g_rsn, (uint32_t)g_rsn_len, out, sizeof(out));
    EXPECT(is_hex(out, n, V_MSG2));

    /* 3: checked, the same number again, the group key wrapped with the element the beacon had. */
    EXPECT(wpa_key_parse(m3, (uint32_t)n3, &k));
    EXPECT(k.pairwise && k.ack && k.mic && k.install && k.secure && k.encrypted && k.replay == 2 && k.key_len == 16);
    EXPECT(memcmp(k.nonce, g_anonce, 32) == 0 && k.rsc[0] == 0x0a && k.rsc[1] == 0 && k.total == n3);
    EXPECT(wpa_key_checked(ptk.kck, m3, k.total));
    uint8_t kde[128];
    uint32_t kn = wpa_key_unwrap(ptk.kek, m3 + k.data_at, k.data_len, kde, sizeof(kde));
    EXPECT(kn == k.data_len - 8 && is_hex(kde, kn, V_KDE3));
    struct wpa_gtk gtk;
    EXPECT(wpa_kde_gtk(kde, kn, &gtk) && gtk.id == 1 && is_hex(gtk.key, 16, V_GTK));
    EXPECT(wpa_kde_has_rsn(kde, kn, g_rsn, (uint32_t)g_rsn_len));
    g_rsn[9] ^= 0x04;   /* an access point whose beacon offered another cipher than its handshake confirms */
    EXPECT(!wpa_kde_has_rsn(kde, kn, g_rsn, (uint32_t)g_rsn_len));
    EXPECT(!wpa_kde_has_rsn(kde, kn, g_rsn, (uint32_t)g_rsn_len - 1));

    /* 4. */
    n = wpa_key_build(ptk.kck, 0x0308, k.replay, NULL, NULL, 0, out, sizeof(out));
    EXPECT(is_hex(out, n, V_MSG4));

    /* Later, a new group key, and its answer. */
    EXPECT(wpa_key_parse(g1, (uint32_t)ng, &k));
    EXPECT(!k.pairwise && k.ack && k.mic && k.secure && k.encrypted && !k.install && k.replay == 3);
    EXPECT(wpa_key_checked(ptk.kck, g1, k.total));
    kn = wpa_key_unwrap(ptk.kek, g1 + k.data_at, k.data_len, kde, sizeof(kde));
    EXPECT(kn == 24 && wpa_kde_gtk(kde, kn, &gtk) && gtk.id == 2 && is_hex(gtk.key, 16, V_GTK2));
    EXPECT(!wpa_kde_has_rsn(kde, kn, g_rsn, (uint32_t)g_rsn_len));
    n = wpa_key_build(ptk.kck, 0x0300, k.replay, NULL, NULL, 0, out, sizeof(out));
    EXPECT(is_hex(out, n, V_GROUP2));

    free(m1);
    free(m3);
    free(g1);
}

/* What is no handshake frame, or one that was changed on the way, is refused. */
static void test_refused(void)
{
    vectors();
    size_t n3;
    uint8_t *m3 = bytes_of(V_MSG3, &n3);
    struct wpa_key k;

    /* Cut at every length: refused, each in memory of exactly that size. */
    for (size_t n = 0; n < n3; n++) {
        uint8_t *cut = malloc(n == 0 ? 1 : n);
        memcpy(cut, m3, n);
        EXPECT(!wpa_key_parse(cut, (uint32_t)n, &k));
        free(cut);
    }
    /* Padded after its own length, as a short frame on Ethernet is: taken, and the check covers what it says. */
    uint8_t *padded = calloc(1, n3 + 9);
    memcpy(padded, m3, n3);
    EXPECT(wpa_key_parse(padded, (uint32_t)n3 + 9, &k) && k.total == n3 && wpa_key_checked(g_kck, padded, k.total));
    free(padded);

    /* Every bit of the checked frame, changed: either it is no frame any more, or its check fails. */
    for (size_t i = 0; i < n3; i++) {
        for (unsigned bit = 0; bit < 8; bit++) {
            m3[i] ^= (uint8_t)(1u << bit);
            bool passes = wpa_key_parse(m3, (uint32_t)n3, &k) && k.total <= n3 && wpa_key_checked(g_kck, m3, k.total);
            EXPECT(!passes);
            m3[i] ^= (uint8_t)(1u << bit);
        }
    }
    EXPECT(wpa_key_parse(m3, (uint32_t)n3, &k) && wpa_key_checked(g_kck, m3, k.total));
    uint8_t wrong[16];
    memcpy(wrong, g_kck, 16);
    wrong[15] ^= 0x80;
    EXPECT(!wpa_key_checked(wrong, m3, k.total));
    EXPECT(!wpa_key_checked(g_kck, m3, 98));

    /* The kinds this version does not speak. */
    uint8_t f[160];
    memcpy(f, m3, n3);
    f[4] = 254;                       /* WPA's first version's descriptor */
    EXPECT(!wpa_key_parse(f, (uint32_t)n3, &k));
    memcpy(f, m3, n3);
    f[6] = (uint8_t)((f[6] & ~7) | 1); /* key descriptor version 1: MD5 and RC4 */
    EXPECT(!wpa_key_parse(f, (uint32_t)n3, &k));
    f[6] = (uint8_t)((f[6] & ~7) | 3); /* and 3: AES-CMAC */
    EXPECT(!wpa_key_parse(f, (uint32_t)n3, &k));
    memcpy(f, m3, n3);
    f[1] = 0;                         /* an EAP packet, not a key */
    EXPECT(!wpa_key_parse(f, (uint32_t)n3, &k));
    memcpy(f, m3, n3);
    f[98] = (uint8_t)(f[98] + 1);     /* key data that runs past the frame */
    EXPECT(!wpa_key_parse(f, (uint32_t)n3, &k));
    memcpy(f, m3, n3);
    f[3] = 90;                        /* a body shorter than the fixed fields */
    EXPECT(!wpa_key_parse(f, (uint32_t)n3, &k));

    /* Key data: the wrong key, lengths that no wrapped data has, too little room. */
    EXPECT(wpa_key_parse(m3, (uint32_t)n3, &k));
    uint8_t kde[128];
    EXPECT(wpa_key_unwrap(wrong, m3 + k.data_at, k.data_len, kde, sizeof(kde)) == 0);
    EXPECT(wpa_key_unwrap(g_kek, m3 + k.data_at, k.data_len - 1, kde, sizeof(kde)) == 0);
    EXPECT(wpa_key_unwrap(g_kek, m3 + k.data_at, 16, kde, sizeof(kde)) == 0);
    EXPECT(wpa_key_unwrap(g_kek, m3 + k.data_at, k.data_len, kde, k.data_len - 9) == 0);
    EXPECT(wpa_key_unwrap(g_kek, m3 + k.data_at, k.data_len, kde, k.data_len - 8) == k.data_len - 8);

    /* Elements: one that runs past the end, a group key of another size, one in the pairwise key's place, none. */
    struct wpa_gtk gtk;
    static const uint8_t good[] = { 0xdd, 0x16, 0x00, 0x0f, 0xac, 0x01, 0x02, 0x00, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    uint8_t e[40];
    for (size_t n = 0; n < sizeof(good); n++) {
        uint8_t *cut = malloc(n == 0 ? 1 : n);
        memcpy(cut, good, n);
        EXPECT(!wpa_kde_gtk(cut, (uint32_t)n, &gtk));
        free(cut);
    }
    EXPECT(wpa_kde_gtk(good, sizeof(good), &gtk) && gtk.id == 2 && gtk.key[0] == 1 && gtk.key[15] == 16);
    memcpy(e, good, sizeof(good));
    e[6] = 0x00;
    EXPECT(!wpa_kde_gtk(e, sizeof(good), &gtk));
    memcpy(e, good, sizeof(good));
    e[1] = 0x26;   /* a key of 32 bytes: another cipher's */
    memset(e + sizeof(good), 0x55, 16);
    EXPECT(!wpa_kde_gtk(e, sizeof(good) + 16, &gtk));
    /* After other elements and before the padding it is found; after the padding nothing is read. */
    static const uint8_t before[] = { 0x30, 0x02, 0x01, 0x00, 0xdd, 0x05, 0x00, 0x0f, 0xac, 0x04, 0x99 };
    memcpy(e, before, sizeof(before));
    memcpy(e + sizeof(before), good, sizeof(good));
    EXPECT(wpa_kde_gtk(e, sizeof(before) + sizeof(good), &gtk) && gtk.id == 2);
    e[0] = 0xdd;
    e[1] = 0x00;
    EXPECT(!wpa_kde_gtk(e, sizeof(before) + sizeof(good), &gtk));

    /* A frame into too little room is not written. */
    uint8_t out[121];
    memset(out, 0xee, sizeof(out));
    EXPECT(wpa_key_build(g_kck, 0x0108, 1, g_snonce, g_rsn, 22, out, 120) == 0 && out[0] == 0xee && out[120] == 0xee);
    EXPECT(wpa_key_build(g_kck, 0x0108, 1, g_snonce, g_rsn, 22, out, 121) == 121);
    free(m3);
}

/* IEEE 802.11-2020 J.6.4: CCMP's test vector. */
static void test_ccmp_standard(void)
{
    static const uint8_t tk[16] = { 0xc9, 0x7c, 0x1f, 0x67, 0xce, 0x37, 0x11, 0x85, 0x51, 0x4a, 0x8a, 0x19, 0xf2, 0xbd, 0xd5, 0x2f };
    uint8_t header[24], body[64], ccmp[8], mic[8];
    unhex(header, "0848c32c0fd2e128a57c5030f1844408abaea5b8fcba8033");
    size_t n = unhex(body, "f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050");
    struct aes128_key key;
    aes128_set_key(&key, tk);
    EXPECT(n == 20 && wpa_ccmp_seal(&key, header, 24, 0xb5039776e70cull, 0, body, 20, ccmp, mic));
    EXPECT(is_hex(ccmp, 8, "0ce70020769703b5"));
    EXPECT(is_hex(body, 20, "f3d0a2fe9a3dbf2342a643e43246e80c3c04d019"));
    EXPECT(is_hex(mic, 8, "7845ce0b16f97623"));

    /* And back, as the frame arrives: the eight bytes, the body, the check. */
    uint8_t rest[36];
    memcpy(rest, ccmp, 8);
    memcpy(rest + 8, body, 20);
    memcpy(rest + 28, mic, 8);
    uint64_t pn = 0;
    uint8_t id = 9;
    EXPECT(wpa_ccmp_pn(rest, &pn, &id) && pn == 0xb5039776e70cull && id == 0);
    EXPECT(wpa_ccmp_open(&key, header, 24, rest, 36) == 20);
    EXPECT(is_hex(rest + 8, 20, "f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050"));
    aes128_wipe(&key);
}

/* One frame shape sealed and opened: the result is Python's; what a retransmission may change does not matter, and
 * anything else that is changed is refused. */
static void shape(const char *header_hex, const char *sealed_hex, uint64_t pn, uint8_t id)
{
    size_t hn, sn, bn;
    uint8_t *header = bytes_of(header_hex, &hn), *sealed = bytes_of(sealed_hex, &sn), *plain = bytes_of(V_BODY, &bn);
    struct aes128_key key;
    aes128_set_key(&key, g_tk);
    uint8_t *body = malloc(bn), ccmp[8], mic[8];
    memcpy(body, plain, bn);
    EXPECT(sn == 8 + bn + 8 && wpa_ccmp_seal(&key, header, (uint32_t)hn, pn, id, body, (uint32_t)bn, ccmp, mic));
    EXPECT(memcmp(ccmp, sealed, 8) == 0 && memcmp(body, sealed + 8, bn) == 0 && memcmp(mic, sealed + 8 + bn, 8) == 0);

    uint8_t *rest = malloc(sn);
    uint64_t got_pn;
    uint8_t got_id;
    memcpy(rest, sealed, sn);
    EXPECT(wpa_ccmp_pn(rest, &got_pn, &got_id) && got_pn == pn && got_id == id);
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == (int32_t)bn && memcmp(rest + 8, plain, bn) == 0);

    /* The retry, power and more-data flags, and the sequence number: not covered. */
    header[1] ^= 0x38;
    header[22] ^= 0xf0;
    header[23] ^= 0xff;
    memcpy(rest, sealed, sn);
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == (int32_t)bn);
    header[1] ^= 0x38;
    header[22] ^= 0xf0;
    header[23] ^= 0xff;

    /* Each address, the fragment number, the direction, the traffic class: covered. */
    static const unsigned covered[] = { 4, 9, 10, 15, 16, 21 };
    for (unsigned i = 0; i < sizeof(covered) / sizeof(covered[0]); i++) {
        header[covered[i]] ^= 0x01;
        memcpy(rest, sealed, sn);
        EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);
        header[covered[i]] ^= 0x01;
    }
    header[22] ^= 0x01;
    memcpy(rest, sealed, sn);
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);
    header[22] ^= 0x01;
    if ((header[0] & 0x80) != 0) {
        header[hn - 2] ^= 0x01;
        memcpy(rest, sealed, sn);
        EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);
        header[hn - 2] ^= 0x01;
    }
    if ((header[1] & 3) == 3) {
        header[24] ^= 0x01;
        memcpy(rest, sealed, sn);
        EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);
        header[24] ^= 0x01;
    }
    /* Every byte after the header, changed: the packet number, the body, the check. */
    for (size_t i = 0; i < sn; i++) {
        if (i == 2 || i == 3)
            continue;   /* reserved bits and the key's place: not part of the nonce; the caller picks the key by it */
        memcpy(rest, sealed, sn);
        rest[i] ^= 0x10;
        EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);
    }
    /* Too short to have a check; a header of another length than its own bits say; and no CCMP header at all. */
    memcpy(rest, sealed, sn);
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, rest, 15) == -1);
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn - 1, rest, (uint32_t)sn) == -1);
    EXPECT(!wpa_ccmp_seal(&key, header, (uint32_t)hn - 2, pn, id, body, (uint32_t)bn, ccmp, mic));
    rest[3] &= (uint8_t)~0x20;
    EXPECT(!wpa_ccmp_pn(rest, &got_pn, &got_id) && wpa_ccmp_open(&key, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);
    /* Under another key. */
    struct aes128_key other;
    uint8_t wrong[16];
    memcpy(wrong, g_tk, 16);
    wrong[0] ^= 1;
    aes128_set_key(&other, wrong);
    memcpy(rest, sealed, sn);
    EXPECT(wpa_ccmp_open(&other, header, (uint32_t)hn, rest, (uint32_t)sn) == -1);

    free(header);
    free(sealed);
    free(plain);
    free(body);
    free(rest);
}

static void test_ccmp_shapes(void)
{
    vectors();
    shape(V_PLAIN_HEADER, V_PLAIN_SEALED, 1, 0);
    shape(V_QOS_HEADER, V_QOS_SEALED, 0x0000a1b2c3d4ull, 0);
    shape(V_FOUR_HEADER, V_FOUR_SEALED, 0xfffffffffffeull, 0);
    shape(V_BOTH_HEADER, V_BOTH_SEALED, 0x010203040506ull, 2);
    /* A retransmission's frame is sealed to the same bytes. */
    EXPECT(strcmp(V_PLAIN_SEALED, V_RETRIED_SEALED) == 0);
    shape(V_RETRIED_HEADER, V_RETRIED_SEALED, 1, 0);

    /* A frame with no body: sixteen bytes after the header. */
    size_t hn, sn;
    uint8_t *header = bytes_of(V_PLAIN_HEADER, &hn), *sealed = bytes_of(V_EMPTY_SEALED, &sn);
    struct aes128_key key;
    aes128_set_key(&key, g_tk);
    uint8_t none[1], ccmp[8], mic[8];
    EXPECT(sn == 16 && wpa_ccmp_seal(&key, header, (uint32_t)hn, 2, 0, none, 0, ccmp, mic));
    EXPECT(memcmp(ccmp, sealed, 8) == 0 && memcmp(mic, sealed + 8, 8) == 0);
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, sealed, 16) == 0);

    /* What is no data frame has no CCMP: a beacon's header, a control frame's. */
    header[0] = 0x80;
    EXPECT(!wpa_ccmp_seal(&key, header, (uint32_t)hn, 3, 0, none, 0, ccmp, mic));
    header[0] = 0xb4;
    EXPECT(wpa_ccmp_open(&key, header, (uint32_t)hn, sealed, 16) == -1);
    free(header);
    free(sealed);
}

static const struct host_test tests[] = {
    { "wpa: the PRF", test_prf },
    { "wpa: the pairwise keys", test_ptk },
    { "wpa: a handshake", test_handshake },
    { "wpa: frames that are refused", test_refused },
    { "wpa: CCMP, the standard's vector", test_ccmp_standard },
    { "wpa: CCMP, every header shape", test_ccmp_shapes },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
