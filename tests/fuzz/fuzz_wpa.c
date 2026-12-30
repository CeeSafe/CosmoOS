/*
 * fuzz_wpa.c - the WPA2 handshake's and CCMP's decoders (kernel-services/network/wpa.cee) against bytes that anyone
 * in range can send (docs/verification/design.md; docs/kernel-services/network/invariants.md, N38).
 *
 * The input is read twice: as an EAPOL-Key frame (what follows a data frame's header and type), and as a whole
 * encrypted data frame. The keys are the model's (tests/host/wpa_vectors.py), so the seeds, which are the model's
 * frames, pass their checks, and the mutator works on what lies behind a check as well as before it.
 *
 * Assertions: nothing reads or writes outside its buffer (ASan: each buffer has exactly its size); a parsed frame's
 * key data lies inside what the frame says is its length, and that inside the frame; what unwraps is eight bytes shorter than what was wrapped, and a multiple of eight;
 * a group's key is found only with a number of two bits; a frame that opens is its body, sixteen bytes shorter; and
 * a frame whose check holds still holds it after being parsed again (nothing parses differently the second time).
 */

#include "fuzz.h"
#include "../host/wpa_vectors.h"

#include <kernel/aes.h>
#include <kernel/wlan.h>
#include <kernel/net/wlanparse.h>
#include <kernel/net/wpa.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_kck[16], g_kek[16], g_tk[16], g_rsn[22];
static struct aes128_key g_key;

static size_t unhex(uint8_t *out, size_t cap, const char *hex)
{
    size_t n = strlen(hex) / 2;
    if (n > cap)
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc, (void)argv;
    unhex(g_kck, 16, V_KCK), unhex(g_kek, 16, V_KEK), unhex(g_tk, 16, V_TK), unhex(g_rsn, 22, V_RSN);
    aes128_set_key(&g_key, g_tk);
    return 0;
}

size_t fuzz_max_len(void)
{
    return 1700;   /* a little more than the longest frame a station takes */
}

static void as_key(const uint8_t *data, size_t size)
{
    uint8_t *frame = malloc(size == 0 ? 1 : size);
    FUZZ_ASSERT(frame != NULL);
    memcpy(frame, data, size);
    struct wpa_key k;
    if (wpa_key_parse(frame, (uint32_t)size, &k)) {
        FUZZ_ASSERT(k.total >= 99 && k.total <= size && k.data_at == 99 && k.data_at + k.data_len <= k.total);
        FUZZ_ASSERT(k.version == 2);
        bool checked = wpa_key_checked(g_kck, frame, k.total);
        struct wpa_key again;
        FUZZ_ASSERT(wpa_key_parse(frame, k.total, &again) && again.replay == k.replay && again.data_len == k.data_len);
        FUZZ_ASSERT(wpa_key_checked(g_kck, frame, k.total) == checked);
        /* The key data as it is (a first message's is not encrypted), and unwrapped. */
        struct wpa_gtk g;
        memset(&g, 0xa5, sizeof(g));
        if (wpa_kde_gtk(frame + k.data_at, k.data_len, &g))
            FUZZ_ASSERT(g.id <= 3);
        (void)wpa_kde_has_rsn(frame + k.data_at, k.data_len, g_rsn, sizeof(g_rsn));
        if (k.data_len <= 168) {
            uint8_t *plain = malloc(160);
            FUZZ_ASSERT(plain != NULL);
            uint32_t n = wpa_key_unwrap(g_kek, frame + k.data_at, k.data_len, plain, 160);
            if (n != 0) {
                FUZZ_ASSERT(n == k.data_len - 8 && n % 8 == 0 && n >= 16);
                if (wpa_kde_gtk(plain, n, &g))
                    FUZZ_ASSERT(g.id <= 3);
                (void)wpa_kde_has_rsn(plain, n, g_rsn, sizeof(g_rsn));
            }
            free(plain);
        }
        /* Into a buffer that is too small: nothing, and nothing written past it. */
        if (k.data_len >= 24) {
            uint8_t *small = malloc(k.data_len - 9);
            FUZZ_ASSERT(small != NULL);
            FUZZ_ASSERT(wpa_key_unwrap(g_kek, frame + k.data_at, k.data_len, small, k.data_len - 9) == 0);
            free(small);
        }
    }
    free(frame);
}

static void as_data(const uint8_t *data, size_t size)
{
    uint8_t *frame = malloc(size == 0 ? 1 : size);
    FUZZ_ASSERT(frame != NULL);
    memcpy(frame, data, size);
    struct wlan_header h;
    if (wlan_parse_header(frame, (uint32_t)size, &h) && h.kind == 2 && size >= (size_t)h.hlen + 16) {
        uint64_t pn = 0;
        uint8_t id = 0xff;
        if (wpa_ccmp_pn(frame + h.hlen, &pn, &id))
            FUZZ_ASSERT(id <= 3 && pn < (1ull << 48));
        int32_t n = wpa_ccmp_open(&g_key, frame, h.hlen, frame + h.hlen, (uint32_t)(size - h.hlen));
        FUZZ_ASSERT(n == -1 || (size_t)n == size - h.hlen - 16);
    }
    free(frame);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    as_key(data, size);
    as_data(data, size);
    return 0;
}

/* Seeds: the model's handshake, message by message, and its encrypted frames of each header shape. */
static size_t seed_frame(uint8_t *buf, size_t cap, const char *header, const char *sealed)
{
    size_t n = unhex(buf, cap, header);
    size_t m = n != 0 ? unhex(buf + n, cap - n, sealed) : 0;
    return m != 0 ? n + m : 0;
}

size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    switch (i) {
    case 0: return unhex(buf, cap, V_MSG1);
    case 1: return unhex(buf, cap, V_MSG2);
    case 2: return unhex(buf, cap, V_MSG3);
    case 3: return unhex(buf, cap, V_MSG4);
    case 4: return unhex(buf, cap, V_GROUP1);
    case 5: return unhex(buf, cap, V_KDE3);
    case 6: return seed_frame(buf, cap, V_PLAIN_HEADER, V_PLAIN_SEALED);
    case 7: return seed_frame(buf, cap, V_QOS_HEADER, V_QOS_SEALED);
    case 8: return seed_frame(buf, cap, V_FOUR_HEADER, V_FOUR_SEALED);
    case 9: return seed_frame(buf, cap, V_BOTH_HEADER, V_BOTH_SEALED);
    case 10: return seed_frame(buf, cap, V_PLAIN_HEADER, V_EMPTY_SEALED);
    case 11: return unhex(buf, cap, S_REKEY_IN);
    default: return 0;
    }
}
