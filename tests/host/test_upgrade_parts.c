/*
 * test_upgrade_parts.c - cosmo-upgrade's pure CeeSafe parts on the host:
 * userland/system/upgrade_parts.cee, the C generated from it built for the
 * host. The boot archive's header fields (a ustar number, a ".." name) and
 * the rewrite of the project's old address in a text (docs/development.md,
 * "The project's addresses"). The files around that rewrite are
 * upgrade_conf.cee's, built for CosmoOS only (its open flags are the
 * system's).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* upgrade_parts.cee's exports, as cosmo-upgrade.c declares them too. */
uint64_t upgrade_ustar_octal(const uint8_t *f, size_t n, int32_t *ok);
bool upgrade_has_dotdot(const char *name);
uint32_t upgrade_kernel_reads(const uint8_t *elf, size_t len);
uint32_t upgrade_security_version(const uint8_t *elf, size_t len);
uint32_t upgrade_address_move_text(uint8_t *buf, size_t n);
bool upgrade_loader_trusts(const uint8_t *ldr, size_t len, const uint8_t *manifest);
bool upgrade_same_signer(const uint8_t *a, size_t an, const uint8_t *b, size_t bn);

/* The real one is test_crypto's: here a key verifies what is signed with its first byte. */
bool ed25519_verify(const uint8_t sig[64], const void *msg, size_t len, const uint8_t pub[32]);
bool ed25519_verify(const uint8_t sig[64], const void *msg, size_t len, const uint8_t pub[32])
{
    return len == 280 && memcmp(msg, "set", 3) == 0 && sig[0] == pub[0] && sig[63] == pub[31];
}

static int g_fail;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            fprintf(stderr, "test_upgrade_parts: FAIL %s (line %d)\n", #c, __LINE__); \
            g_fail++;                                                         \
        }                                                                     \
    } while (0)

static uint64_t oct(const char *f, size_t n, int32_t *ok)
{
    *ok = 1;
    return upgrade_ustar_octal((const uint8_t *)f, n, ok);
}

#define OLD "https://vkuttyp.github.io/CosmoOS/"
#define NEW "https://ceesafe.github.io/CosmoOS/"

/* A PE file as scripts/efisign.py leaves one: nothing but what is read. `cert` is its certificate. */
static size_t signed_file(uint8_t *f, const uint8_t *cert, size_t n)
{
    static const uint8_t head[] = { 0x02, 1, 1, 0x31, 0, 0x30, 2, 0x05, 0 };   /* version, digests, content */
    memset(f, 0, 0x400);
    f[0x3C] = 0x80;
    size_t at = 0x208, a = at + 8 + 4;
    uint8_t *p = f + a;
    memcpy(p, "\x06\x01\x2A", 3);                /* the OID */
    size_t data = sizeof(head) + 3 + n;
    p[3] = 0xA0, p[4] = 0x81, p[5] = (uint8_t)(data + 3);
    p[6] = 0x30, p[7] = 0x81, p[8] = (uint8_t)data;
    memcpy(p + 9, head, sizeof(head));
    p[9 + sizeof(head)] = 0xA0, p[10 + sizeof(head)] = 0x81, p[11 + sizeof(head)] = (uint8_t)n;
    memcpy(p + 12 + sizeof(head), cert, n);
    size_t whole = 9 + data;
    f[at + 8] = 0x30, f[at + 9] = 0x82, f[at + 10] = 0, f[at + 11] = (uint8_t)whole;
    size_t len = 8 + 4 + whole, size = (len + 7) & ~(size_t)7;
    f[at] = (uint8_t)len;
    f[0x80 + 24 + 144] = 0x08, f[0x80 + 24 + 145] = 0x02;
    f[0x80 + 24 + 148] = (uint8_t)size;
    return at + size;
}

static void loaders(void)
{
    /* the ring: an id, then the key it is the id of */
    uint8_t ldr[200], man[380] = "set", *sig = man + 280, *id = sig + 64;
    memset(ldr, 1, sizeof(ldr));
    memcpy(id, "\1\1\2\3\4\5\6\7", 8);
    sig[0] = 7, sig[63] = 9;
    CHECK(!upgrade_loader_trusts(ldr, sizeof(ldr), man));
    memcpy(ldr + 160, id, 8);          /* the last place it fits in whole */
    CHECK(!upgrade_loader_trusts(ldr, sizeof(ldr), man));
    ldr[168] = 7, ldr[199] = 9;
    CHECK(upgrade_loader_trusts(ldr, sizeof(ldr), man));
    CHECK(!upgrade_loader_trusts(ldr, sizeof(ldr) - 1, man));
    CHECK(!upgrade_loader_trusts(ldr, 0, man));

    static uint8_t a[0x400], b[0x400], cut[0x400];
    uint8_t one[60] = { 0x30, 58, 1 }, two[60] = { 0x30, 58, 2 }, longer[62] = { 0x30, 60, 1 };
    size_t n = signed_file(a, one, sizeof(one)), m = signed_file(b, one, sizeof(one));
    b[0x100] = 5;                       /* another program by the same signer */
    CHECK(upgrade_same_signer(a, n, b, m));
    m = signed_file(b, two, sizeof(two));
    CHECK(!upgrade_same_signer(a, n, b, m));
    m = signed_file(b, longer, sizeof(longer));
    CHECK(!upgrade_same_signer(a, n, b, m));
    CHECK(!upgrade_same_signer(b, 0, b, 0));
    memset(b, 0, sizeof(b));            /* unsigned, both or one */
    b[0x3C] = 0x80;
    CHECK(!upgrade_same_signer(b, sizeof(b), b, sizeof(b)));
    CHECK(!upgrade_same_signer(a, n, b, sizeof(b)));
    /* cut short anywhere, or any byte of it changed: an answer, never a read outside (the sanitizers watch) */
    for (size_t i = 0; i < n; i++) {
        uint8_t *exact = malloc(i ? i : 1);
        memcpy(exact, a, i);
        CHECK(!upgrade_same_signer(exact, i, a, n));
        free(exact);
        for (int v = 0; v < 256; v += (i >= 0x208 || i == 0x3C) ? 1 : 85) {
            memcpy(cut, a, n);
            cut[i] = (uint8_t)v;
            (void)upgrade_same_signer(cut, n, a, n);
        }
    }
}

int main(void)
{
    loaders();
    int32_t ok;
    /* ustar numbers: digits after spaces, then NULs or spaces. */
    CHECK(oct("0000644\0", 8, &ok) == 0644 && ok == 1);
    CHECK(oct("  17 \0\0\0", 8, &ok) == 017 && ok == 1);
    CHECK(oct("00000001000\0", 12, &ok) == 01000 && ok == 1);
    CHECK(oct("\0\0\0\0\0\0\0\0", 8, &ok) == 0 && ok == 1);
    CHECK((oct("0000648\0", 8, &ok), ok == 0));      /* an 8 */
    CHECK((oct("12 3\0\0\0\0", 8, &ok), ok == 0));   /* a digit after the field's end */
    CHECK((oct("12x\0\0\0\0\0", 8, &ok), ok == 0));
    /* an already failed field stays failed */
    ok = 0;
    CHECK((upgrade_ustar_octal((const uint8_t *)"0644\0\0\0\0", 8, &ok), ok == 0));

    /* ".." as a whole component only */
    CHECK(upgrade_has_dotdot(".."));
    CHECK(upgrade_has_dotdot("../etc/passwd"));
    CHECK(upgrade_has_dotdot("etc/../passwd"));
    CHECK(upgrade_has_dotdot("etc//..//x"));
    CHECK(upgrade_has_dotdot("etc/.."));
    CHECK(!upgrade_has_dotdot("etc/..x"));
    CHECK(!upgrade_has_dotdot("etc/x.."));
    CHECK(!upgrade_has_dotdot("etc/.../x"));
    CHECK(!upgrade_has_dotdot("etc/./x"));
    CHECK(!upgrade_has_dotdot(""));

    /* the address in a buffer: every occurrence, in place, nothing else changed */
    char text[] = "local file:///var/lib/pkg/repo\ncosmoos " OLD "repo/aarch64\n# " OLD "\nother https://example.com/\n";
    char want[] = "local file:///var/lib/pkg/repo\ncosmoos " NEW "repo/aarch64\n# " NEW "\nother https://example.com/\n";
    CHECK(upgrade_address_move_text((uint8_t *)text, strlen(text)) == 2 && strcmp(text, want) == 0);
    CHECK(upgrade_address_move_text((uint8_t *)text, strlen(text)) == 0);   /* already moved */
    char cut[] = OLD;
    CHECK(upgrade_address_move_text((uint8_t *)cut, strlen(cut) - 1) == 0);   /* a prefix cut short is not one */
    CHECK(upgrade_address_move_text((uint8_t *)"", 0) == 0);

    /* what a kernel image says of itself: the note is found wherever it is, on four bytes, and only whole */
    static uint8_t elf[4096];
    static const uint8_t note[24] = { 6, 0, 0, 0, 4, 0, 0, 0, 2, 0, 0, 0, 'C', 'O', 'S', 'M', 'O', 0, 0, 0, 0x34, 0x12 };
    CHECK(upgrade_security_version(elf, sizeof(elf)) == 0 && upgrade_kernel_reads(elf, sizeof(elf)) == 11);
    memcpy(elf + 1000, note, sizeof(note));
    memcpy(elf + 2001, "cosmofs-format-max=15", 21);
    CHECK(upgrade_security_version(elf, sizeof(elf)) == 0x1234 && upgrade_kernel_reads(elf, sizeof(elf)) == 15);
    CHECK(upgrade_security_version(elf, 1023) == 0 && upgrade_security_version(elf, 1024) == 0x1234);
    CHECK(upgrade_kernel_reads(elf, 2020) == 11 && upgrade_kernel_reads(elf, 2021) == 1);
    elf[1008] = 1;   /* the protocol's note, not this one */
    CHECK(upgrade_security_version(elf, sizeof(elf)) == 0);
    CHECK(upgrade_security_version(elf, 0) == 0 && upgrade_kernel_reads(elf, 3) == 11);

    if (g_fail) {
        fprintf(stderr, "test_upgrade_parts: %d failed\n", g_fail);
        return 1;
    }
    printf("test_upgrade_parts: ok\n");
    return 0;
}
