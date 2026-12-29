/*
 * fuzz_wlan.c - Wi-Fi's frame decoders (kernel-services/network/wlanparse.cee) against bytes that anyone in range can
 * send (docs/verification/design.md; docs/kernel-services/network/invariants.md, N37).
 *
 * The input's first byte is the channel the radio was on; the rest is a frame as a driver hands it to wlan_rx.
 * Assertions: the decoders never read outside the frame (ASan: the frame is a buffer of exactly its size), and what
 * they accept is within the limits its users rely on: a name of at most 32 bytes, a channel that exists with its
 * band, at most 16 rates, an RSN element kept whole or not at all, and "this version can join it" only for an open
 * network or one whose every frame is CCMP and whose key comes from a passphrase.
 */

#include "fuzz.h"

#include <kernel/wlan.h>
#include <kernel/net/wlanparse.h>

#include <stdlib.h>
#include <string.h>

size_t fuzz_max_len(void)
{
    return 2400;   /* the longest frame 802.11 carries, and a little */
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;
    uint8_t heard = data[0];
    size_t len = size - 1;
    uint8_t *frame = malloc(len == 0 ? 1 : len);
    FUZZ_ASSERT(frame != NULL);
    memcpy(frame, data + 1, len);

    struct wlan_header h;
    if (wlan_parse_header(frame, (uint32_t)len, &h)) {
        FUZZ_ASSERT(h.kind == 0 || h.kind == 2);
        FUZZ_ASSERT(h.subtype <= 15 && h.tid <= 15 && h.seq <= 0xfff && h.fragment <= 15);
        FUZZ_ASSERT(h.hlen >= 24 && h.hlen <= 36 && h.hlen <= len);
        FUZZ_ASSERT(!h.qos || h.kind == 2);
        FUZZ_ASSERT(memcmp(h.addr1, frame + 4, 6) == 0 && memcmp(h.addr3, frame + 16, 6) == 0);
    } else {
        FUZZ_ASSERT(h.hlen == 0);
    }

    struct wlan_bss b;
    memset(&b, 0xa5, sizeof(b));
    if (wlan_parse_beacon(frame, (uint32_t)len, heard, &b)) {
        FUZZ_ASSERT(len >= 36 && (frame[0] == 0x80 || frame[0] == 0x50));
        FUZZ_ASSERT(b.ssid_len <= 32 && b.nrates <= 16 && b.security <= 7 && b.flags <= 7 && b.band <= 1);
        FUZZ_ASSERT(b.band == 0 ? b.channel >= 1 && b.channel <= 14 : b.channel >= 36 && b.channel <= 177);
        FUZZ_ASSERT((b.bssid[0] & 1) == 0 && memcmp(b.bssid, frame + 16, 6) == 0);
        FUZZ_ASSERT(b.rssi == 0 && b.seen_ns == 0);
        for (unsigned i = b.ssid_len; i < 32; i++)
            FUZZ_ASSERT(b.ssid[i] == 0);
        for (unsigned i = 0; i < 16; i++)
            FUZZ_ASSERT(i < b.nrates ? (b.rates[i] & 0x7f) != 0 : b.rates[i] == 0);
        if ((b.flags & 2) != 0)   /* a network that keeps its name to itself has none here */
            FUZZ_ASSERT(b.ssid_len == 0);
        FUZZ_ASSERT(b.rsn_len <= sizeof(b.rsn));
        if (b.rsn_len != 0) {
            FUZZ_ASSERT(b.rsn_len >= 4 && b.rsn[0] == 48 && b.rsn[1] == b.rsn_len - 2 && b.rsn[2] == 1 && b.rsn[3] == 0);
            FUZZ_ASSERT(b.security >= 3 && b.security <= 7);
        }
        for (unsigned i = b.rsn_len; i < sizeof(b.rsn); i++)
            FUZZ_ASSERT(b.rsn[i] == 0);
        if ((b.flags & 1) != 0) {
            FUZZ_ASSERT((b.flags & 4) == 0);
            if (b.security != 0) {
                FUZZ_ASSERT(b.security == 3 || b.security == 4);
                FUZZ_ASSERT((b.akm & 2) != 0 && (b.pairwise & 4) != 0 && b.group == 4 && b.rsn_len != 0);
                FUZZ_ASSERT((b.rsn_caps & 0x40) == 0);
            }
        }
    }
    free(frame);
    return 0;
}

/* Seeds: a home network's beacon as access points send it, a probe response, an open network, and edge cases the
 * mutator would take a while to find. */
static size_t seed_beacon(uint8_t *b, size_t cap, bool probe, bool rsn)
{
    static const uint8_t frame[] = {
        11,                                                   /* heard on channel 11 */
        0x80, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x00, 0x1d, 0x7e, 0xaa, 0xbb, 0xcc, 0x00, 0x1d, 0x7e, 0xaa, 0xbb, 0xcc, 0x10, 0x00,
        1, 2, 3, 4, 5, 6, 7, 8, 100, 0, 0x11, 0x04,
        0, 4, 'H', 'o', 'm', 'e',
        1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24,
        3, 1, 6,
        50, 4, 0x30, 0x48, 0x60, 0x6c,
        61, 22, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        221, 24, 0x00, 0x50, 0xf2, 0x02, 0x01, 0x01, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0,
        48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0x0c, 0x00,
    };
    size_t n = sizeof(frame) - (rsn ? 0 : 22);
    if (cap < n)
        return 0;
    memcpy(b, frame, n);
    if (probe)
        b[1] = 0x50;
    if (!rsn)
        b[35] = 0x01;   /* no privacy */
    return n;
}

size_t fuzz_seed(unsigned i, uint8_t *buf, size_t cap)
{
    switch (i) {
    case 0: return seed_beacon(buf, cap, false, true);
    case 1: return seed_beacon(buf, cap, true, true);
    case 2: return seed_beacon(buf, cap, false, false);
    case 3: {   /* an element whose length runs past the frame */
        size_t n = seed_beacon(buf, cap, false, true);
        if (n)
            buf[n - 21] = 0x40;
        return n;
    }
    case 4: {   /* a list of ciphers longer than its element */
        size_t n = seed_beacon(buf, cap, false, true);
        if (n)
            buf[n - 14] = 9;
        return n;
    }
    case 5: {   /* a name of 33 bytes: the element's length, with what follows as its body */
        size_t n = seed_beacon(buf, cap, false, true);
        if (n)
            buf[38] = 33;
        return n;
    }
    case 6: {   /* a data frame with every optional field of its header */
        static const uint8_t d[] = { 1, 0x88, 0xc3, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 0x10, 0,
                                     4, 4, 4, 4, 4, 4, 0x05, 0, 0, 0, 0, 0, 0xaa, 0xaa };
        if (cap < sizeof(d))
            return 0;
        memcpy(buf, d, sizeof(d));
        return sizeof(d);
    }
    default: return 0;
    }
}
