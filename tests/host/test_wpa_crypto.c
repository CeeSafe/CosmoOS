/*
 * test_wpa_crypto.c - What WPA2 is built from (kernel/security/sha1.cee, aes.cee), on the host under ASan/UBSan,
 * against the standards' own vectors: SHA-1 (FIPS 180-4's examples), HMAC-SHA1 (RFC 2202), PBKDF2 (RFC 6070, and
 * IEEE 802.11-2020 J.4.2's passphrases), AES-128 (FIPS 197 appendices B and C.1), CCM (RFC 3610's packet vectors) and
 * the key wrap (RFC 3394, 4.1).
 */

#include "harness.h"

#include <kernel/aes.h>
#include <kernel/sha1.h>

#include <stdio.h>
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

static bool is_hex(const uint8_t *got, const char *hex)
{
    uint8_t want[256];
    size_t n = unhex(want, hex);
    return memcmp(got, want, n) == 0;
}

static bool sha1_is(const void *msg, size_t len, const char *hex)
{
    uint8_t got[20];
    sha1(got, msg, len);
    return is_hex(got, hex);
}

static void test_sha1_vectors(void)
{
    EXPECT(sha1_is("", 0, "da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    EXPECT(sha1_is("abc", 3, "a9993e364706816aba3e25717850c26c9cd0d89d"));
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    EXPECT(sha1_is(two, strlen(two), "84983e441c3bd26ebaae4aa1f95129e5e54670f1"));

    /* One million 'a', fed in odd-sized pieces to exercise buffering. */
    static uint8_t block[1000];
    memset(block, 'a', sizeof(block));
    struct sha1_state s;
    sha1_init(&s);
    size_t left = 1000000;
    size_t piece = 1;
    while (left > 0) {
        size_t n = piece < left ? piece : left;
        sha1_update(&s, block, n);
        left -= n;
        piece = (piece * 7 + 3) % 1000 + 1;
    }
    uint8_t got[20];
    sha1_final(&s, got);
    EXPECT(is_hex(got, "34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
    /* The state is wiped by final. */
    uint8_t zero[sizeof(s)] = { 0 };
    EXPECT(memcmp(&s, zero, sizeof(s)) == 0);
}

/* Every length around the padding's two cases, whole and a byte at a time, give the same digest. */
static void test_sha1_pieces(void)
{
    uint8_t msg[200];
    for (size_t i = 0; i < sizeof(msg); i++)
        msg[i] = (uint8_t)(i * 31 + 7);
    for (size_t len = 0; len <= sizeof(msg); len++) {
        uint8_t whole[20], pieces[20];
        sha1(whole, msg, len);
        struct sha1_state s;
        sha1_init(&s);
        for (size_t i = 0; i < len; i++)
            sha1_update(&s, msg + i, 1);
        sha1_update(&s, NULL, 0);
        sha1_final(&s, pieces);
        EXPECT(memcmp(whole, pieces, 20) == 0);
    }
}

static bool hmac_is(const void *key, size_t keylen, const void *msg, size_t len, const char *hex)
{
    uint8_t got[20], again[20];
    hmac_sha1(key, keylen, msg, len, got);
    struct hmac_sha1_state m;
    hmac_sha1_init(&m, key, keylen);
    hmac_sha1_update(&m, msg, len / 2);
    hmac_sha1_update(&m, (const uint8_t *)msg + len / 2, len - len / 2);
    hmac_sha1_final(&m, again);
    return is_hex(got, hex) && memcmp(got, again, 20) == 0;
}

/* RFC 2202, section 3. */
static void test_hmac_sha1_vectors(void)
{
    uint8_t key[80], data[80];
    memset(key, 0x0b, 20);
    EXPECT(hmac_is(key, 20, "Hi There", 8, "b617318655057264e28bc0b6fb378c8ef146be00"));
    EXPECT(hmac_is("Jefe", 4, "what do ya want for nothing?", 28, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"));
    memset(key, 0xaa, 20);
    memset(data, 0xdd, 50);
    EXPECT(hmac_is(key, 20, data, 50, "125d7342b9ac11cd91a39af48aa17b4f63f175d3"));
    for (int i = 0; i < 25; i++)
        key[i] = (uint8_t)(i + 1);
    memset(data, 0xcd, 50);
    EXPECT(hmac_is(key, 25, data, 50, "4c9007f4026250c6bc8414f9bf50c86c2d7235da"));
    memset(key, 0x0c, 20);
    EXPECT(hmac_is(key, 20, "Test With Truncation", 20, "4c1a03424b55e07fe7f27be1d58bb9324a9a5a04"));
    memset(key, 0xaa, 80);
    const char *six = "Test Using Larger Than Block-Size Key - Hash Key First";
    EXPECT(hmac_is(key, 80, six, strlen(six), "aa4ae5e15272d00e95705637ce8a3b55ed402112"));
    const char *seven = "Test Using Larger Than Block-Size Key and Larger Than One Block-Size Data";
    EXPECT(hmac_is(key, 80, seven, strlen(seven), "e8e99d0f45237d786d6bbaa7965c7808bbff1a91"));
    /* No key and no message are a key and a message. */
    EXPECT(hmac_is("", 0, "", 0, "fbdb1d1b18aa6c08324b7d64b71fb76370690e1d"));
    uint8_t none[20];
    hmac_sha1(NULL, 0, NULL, 0, none);
    EXPECT(is_hex(none, "fbdb1d1b18aa6c08324b7d64b71fb76370690e1d"));
}

static bool pbkdf2_is(const char *password, size_t plen, const char *salt, size_t slen, uint32_t iterations,
                      const char *hex)
{
    uint8_t got[64 + 1];
    size_t n = strlen(hex) / 2;
    got[n] = 0x5a;
    pbkdf2_hmac_sha1(password, plen, salt, slen, iterations, got, n);
    return is_hex(got, hex) && got[n] == 0x5a;
}

/* RFC 6070 (but for its 16,777,216 iterations), then IEEE 802.11-2020 J.4.2: a network's key from its passphrase. */
static void test_pbkdf2_vectors(void)
{
    EXPECT(pbkdf2_is("password", 8, "salt", 4, 1, "0c60c80f961f0e71f3a9b524af6012062fe037a6"));
    EXPECT(pbkdf2_is("password", 8, "salt", 4, 2, "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957"));
    EXPECT(pbkdf2_is("password", 8, "salt", 4, 4096, "4b007901b765489abead49d926f721d065a429c1"));
    EXPECT(pbkdf2_is("passwordPASSWORDpassword", 24, "saltSALTsaltSALTsaltSALTsaltSALTsalt", 36, 4096,
                     "3d2eec4fe41c849b80c8d83662c0e44a8b291a964cf2f07038"));
    EXPECT(pbkdf2_is("pass\0word", 9, "sa\0lt", 5, 4096, "56fa6aa75548099dcc37d7f03425e0c3"));
    /* No iterations count as one. */
    EXPECT(pbkdf2_is("password", 8, "salt", 4, 0, "0c60c80f961f0e71f3a9b524af6012062fe037a6"));

    EXPECT(pbkdf2_is("password", 8, "IEEE", 4, 4096, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e"));
    EXPECT(pbkdf2_is("ThisIsAPassword", 15, "ThisIsASSID", 11, 4096,
                     "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af"));
    EXPECT(pbkdf2_is("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 32, "ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ", 32, 4096,
                     "becb93866bb8c3832cb777c2f559807c8c59afcb6eae734885001300a981cc62"));
}

static bool aes_is(const char *key_hex, const char *plain_hex, const char *cipher_hex)
{
    uint8_t key[16], plain[16], block[16];
    unhex(key, key_hex);
    unhex(plain, plain_hex);
    struct aes128_key k;
    aes128_set_key(&k, key);
    memcpy(block, plain, 16);
    aes128_encrypt(&k, block);
    bool ok = is_hex(block, cipher_hex);
    aes128_decrypt(&k, block);
    ok = ok && memcmp(block, plain, 16) == 0;
    aes128_wipe(&k);
    uint8_t zero[sizeof(k)] = { 0 };
    return ok && memcmp(&k, zero, sizeof(k)) == 0;
}

static void test_aes_vectors(void)
{
    EXPECT(aes_is("000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff",
                  "69c4e0d86a7b0430d8cdb78070b4c55a"));   /* FIPS 197, C.1 */
    EXPECT(aes_is("2b7e151628aed2a6abf7158809cf4f3c", "3243f6a8885a308d313198a2e0370734",
                  "3925841d02dc09fbdc118597196a0b32"));   /* FIPS 197, appendix B */
}

/* The S-box is computed, not looked up: every byte through it and back, by a block of sixteen equal bytes under a key
 * of zeros whose first round key is zeros too. A block's first step is then SubBytes alone, which the whole cipher
 * and its inverse must agree on for all 256 bytes. */
static void test_aes_every_byte(void)
{
    uint8_t key[16] = { 0 };
    struct aes128_key k;
    aes128_set_key(&k, key);
    uint8_t seen[256][16];
    for (unsigned v = 0; v < 256; v++) {
        uint8_t block[16];
        memset(block, (int)v, 16);
        aes128_encrypt(&k, block);
        memcpy(seen[v], block, 16);
        aes128_decrypt(&k, block);
        for (int i = 0; i < 16; i++)
            EXPECT(block[i] == v);
    }
    /* A permutation: no two of them encrypt alike. */
    for (unsigned a = 0; a < 256; a++)
        for (unsigned b = a + 1; b < 256; b++)
            EXPECT(memcmp(seen[a], seen[b], 16) != 0);
}

/* One of RFC 3610's packet vectors: the packet is 0, 1, 2, ..., its first `aad_len` bytes the associated data. */
static bool ccm_packet_is(const char *key_hex, const char *nonce_hex, const uint8_t *aad, size_t aad_len,
                          const uint8_t *plain, size_t len, size_t tag_len, const char *want_hex)
{
    uint8_t key[16], nonce[13], data[64], tag[16], want[80];
    unhex(key, key_hex);
    size_t nonce_len = unhex(nonce, nonce_hex);
    unhex(want, want_hex);
    struct aes128_key k;
    aes128_set_key(&k, key);
    memcpy(data, plain, len);
    bool ok = aes_ccm_seal(&k, nonce, nonce_len, aad, aad_len, data, len, tag, tag_len);
    ok = ok && memcmp(data, want, len) == 0 && memcmp(tag, want + len, tag_len) == 0;
    ok = ok && aes_ccm_open(&k, nonce, nonce_len, aad, aad_len, data, len, tag, tag_len);
    return ok && memcmp(data, plain, len) == 0;
}

static void test_ccm_vectors(void)
{
    uint8_t packet[33];
    for (size_t i = 0; i < sizeof(packet); i++)
        packet[i] = (uint8_t)i;
    const char *key = "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf";
    /* Packet vectors 1 to 4. */
    EXPECT(ccm_packet_is(key, "00000003020100a0a1a2a3a4a5", packet, 8, packet + 8, 23, 8,
                         "588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0"));
    EXPECT(ccm_packet_is(key, "00000004030201a0a1a2a3a4a5", packet, 8, packet + 8, 24, 8,
                         "72c91a36e135f8cf291ca894085c87e3cc15c439c9e43a3ba091d56e10400916"));
    EXPECT(ccm_packet_is(key, "00000005040302a0a1a2a3a4a5", packet, 8, packet + 8, 25, 8,
                         "51b1e5f44a197d1da46b0f8e2d282ae871e838bb64da8596574adaa76fbd9fb0c5"));
    EXPECT(ccm_packet_is(key, "00000006050403a0a1a2a3a4a5", packet, 12, packet + 12, 19, 8,
                         "a28c6865939a9a79faaa5c4c2a9d4a91cdac8c96c861b9c9e61ef1"));
    /* Packet vector 13: another key, and data that are not a count. */
    uint8_t aad[8], plain[23];
    unhex(aad, "0be1a88bace018b1");
    unhex(plain, "08e8cf97d820ea258460e96ad9cf5289054d895ceac47c");
    EXPECT(ccm_packet_is("d7828d13b2b0bdc325a76236df93cc6b", "00412b4ea9cdbe3c9696766cfa", aad, 8, plain, 23, 8,
                         "4cb97f86a2a4689a877947ab8091ef5386a6ffbdd080f8e78cf7cb0cddd7b3"));
}

/* Every length of text and of associated data around the blocks' edges: what is sealed opens, and nothing else does
 * (a bit changed in the text, the tag, the data or the nonce), leaving zeros and not the text. */
static void test_ccm_lengths(void)
{
    uint8_t key[16], nonce[13], aad[40], plain[70], data[70], tag[8];
    for (size_t i = 0; i < sizeof(key); i++)
        key[i] = (uint8_t)(0x40 + i);
    for (size_t i = 0; i < sizeof(aad); i++)
        aad[i] = (uint8_t)(0x80 + i);
    for (size_t i = 0; i < sizeof(plain); i++)
        plain[i] = (uint8_t)(i * 5 + 1);
    struct aes128_key k;
    aes128_set_key(&k, key);
    unsigned serial = 0;
    for (size_t aad_len = 0; aad_len <= sizeof(aad); aad_len += (aad_len < 34 ? 1 : 3)) {
        for (size_t len = 0; len <= sizeof(plain); len++) {
            memset(nonce, 0, sizeof(nonce));
            nonce[0] = (uint8_t)(serial >> 8);
            nonce[1] = (uint8_t)serial++;
            memcpy(data, plain, len);
            EXPECT(aes_ccm_seal(&k, nonce, 13, aad, aad_len, data, len, tag, 8));
            EXPECT(len < 8 || memcmp(data, plain, len) != 0);

            uint8_t back[70];
            memcpy(back, data, len);
            EXPECT(aes_ccm_open(&k, nonce, 13, aad, aad_len, back, len, tag, 8));
            EXPECT(memcmp(back, plain, len) == 0);

            uint8_t zero[70] = { 0 };
            if (len != 0) {
                memcpy(back, data, len);
                back[serial % len] ^= 0x10;
                EXPECT(!aes_ccm_open(&k, nonce, 13, aad, aad_len, back, len, tag, 8));
                EXPECT(memcmp(back, zero, len) == 0);
            }
            memcpy(back, data, len);
            tag[serial % 8] ^= 1;
            EXPECT(!aes_ccm_open(&k, nonce, 13, aad, aad_len, back, len, tag, 8));
            EXPECT(memcmp(back, zero, len) == 0);
            tag[serial % 8] ^= 1;
            if (aad_len != 0) {
                memcpy(back, data, len);
                aad[serial % aad_len] ^= 0x80;
                EXPECT(!aes_ccm_open(&k, nonce, 13, aad, aad_len, back, len, tag, 8));
                aad[serial % aad_len] ^= 0x80;
            }
            memcpy(back, data, len);
            nonce[12] ^= 1;
            EXPECT(!aes_ccm_open(&k, nonce, 13, aad, aad_len, back, len, tag, 8));
        }
    }
}

/* Lengths CCM has no form for are refused, with nothing written. */
static void test_ccm_limits(void)
{
    uint8_t key[16] = { 1 }, nonce[13] = { 2 }, data[16], tag[16];
    static uint8_t aad[0xff00];
    struct aes128_key k;
    aes128_set_key(&k, key);
    memset(data, 0x33, sizeof(data));
    memset(tag, 0x44, sizeof(tag));
    EXPECT(!aes_ccm_seal(&k, nonce, 6, NULL, 0, data, 16, tag, 8));     /* a nonce too short */
    EXPECT(!aes_ccm_seal(&k, nonce, 14, NULL, 0, data, 16, tag, 8));    /* and too long */
    EXPECT(!aes_ccm_seal(&k, nonce, 13, NULL, 0, data, 16, tag, 2));    /* a tag too short */
    EXPECT(!aes_ccm_seal(&k, nonce, 13, NULL, 0, data, 16, tag, 7));    /* odd */
    EXPECT(!aes_ccm_seal(&k, nonce, 13, NULL, 0, data, 16, tag, 18));   /* too long */
    EXPECT(!aes_ccm_seal(&k, nonce, 13, aad, 0xff00, data, 16, tag, 8)); /* data whose length takes more than two bytes */
    EXPECT(!aes_ccm_seal(&k, nonce, 13, NULL, 0, data, 0x10000, tag, 8)); /* a text whose length two bytes cannot say */
    EXPECT(!aes_ccm_open(&k, nonce, 13, NULL, 0, data, 16, tag, 7));
    for (size_t i = 0; i < 16; i++)
        EXPECT(data[i] == 0x33 && tag[i] == 0x44);
    /* The longest associated data, and no text at all: a MAC alone. */
    EXPECT(aes_ccm_seal(&k, nonce, 13, aad, 0xfeff, NULL, 0, tag, 16));
    EXPECT(aes_ccm_open(&k, nonce, 13, aad, 0xfeff, NULL, 0, tag, 16));
    aad[0xfefe] ^= 1;
    EXPECT(!aes_ccm_open(&k, nonce, 13, aad, 0xfeff, NULL, 0, tag, 16));
}

static void test_key_wrap(void)
{
    uint8_t kek[16], plain[160], wrapped[168], back[160];
    for (int i = 0; i < 16; i++)
        kek[i] = (uint8_t)i;
    unhex(plain, "00112233445566778899aabbccddeeff");
    struct aes128_key k;
    aes128_set_key(&k, kek);
    /* RFC 3394, 4.1. */
    EXPECT(aes_key_wrap(&k, plain, 16, wrapped));
    EXPECT(is_hex(wrapped, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"));
    EXPECT(aes_key_unwrap(&k, wrapped, 24, back));
    EXPECT(memcmp(back, plain, 16) == 0);

    /* Every length a group key's message can have: wrapped, unwrapped, and refused after any change. */
    for (size_t i = 0; i < sizeof(plain); i++)
        plain[i] = (uint8_t)(i * 13 + 5);
    for (size_t n = 16; n <= sizeof(plain); n += 8) {
        EXPECT(aes_key_wrap(&k, plain, n, wrapped));
        EXPECT(aes_key_unwrap(&k, wrapped, n + 8, back));
        EXPECT(memcmp(back, plain, n) == 0);
        wrapped[(n * 7) % (n + 8)] ^= 0x20;
        EXPECT(!aes_key_unwrap(&k, wrapped, n + 8, back));
        uint8_t zero[160] = { 0 };
        EXPECT(memcmp(back, zero, n) == 0);
    }
    /* Another key does not unwrap it. */
    EXPECT(aes_key_wrap(&k, plain, 32, wrapped));
    kek[0] ^= 1;
    struct aes128_key other;
    aes128_set_key(&other, kek);
    EXPECT(!aes_key_unwrap(&other, wrapped, 40, back));
    /* Lengths the wrap has no form for. */
    memset(back, 0x66, sizeof(back));
    EXPECT(!aes_key_wrap(&k, plain, 8, wrapped));
    EXPECT(!aes_key_wrap(&k, plain, 20, wrapped));
    EXPECT(!aes_key_unwrap(&k, wrapped, 16, back));
    EXPECT(!aes_key_unwrap(&k, wrapped, 36, back));
    EXPECT(back[0] == 0x66);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "sha1-vectors", test_sha1_vectors },
        { "sha1-pieces", test_sha1_pieces },
        { "hmac-sha1-vectors", test_hmac_sha1_vectors },
        { "pbkdf2-vectors", test_pbkdf2_vectors },
        { "aes-vectors", test_aes_vectors },
        { "aes-every-byte", test_aes_every_byte },
        { "ccm-vectors", test_ccm_vectors },
        { "ccm-lengths", test_ccm_lengths },
        { "ccm-limits", test_ccm_limits },
        { "key-wrap", test_key_wrap },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
