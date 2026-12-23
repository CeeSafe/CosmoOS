/*
 * test_load_option.c - the loader's boot entry bytes on the host:
 * boot/uefi/load_option.cee, the C generated from it built for the host.
 * boot_entry.cee hands it what the firmware returns and stores what it
 * builds (backlog BOOT-12; docs/boot/design.md, "The boot entry").
 *
 * Device paths: their length to the end node, malformed ones refused; the
 * GPT hard-drive node found behind whatever precedes it, a path through
 * USB or SD removable, an MBR partition none; the file a path names, its
 * file-path nodes joined. Load options: the one built is the layout UEFI
 * 2.10 §3.1.3 gives, and it -- or another tool's for the same partition
 * and file, with the controller's nodes before the partition's -- matches
 * that partition and file in any case, and no other. BootOrder: the entry
 * first and once.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

size_t load_option_path_length(const uint8_t *p, size_t cap);
uint32_t load_option_disk(const uint8_t *p, size_t len, uint8_t *hd);
size_t load_option_file(const uint8_t *p, size_t len, uint16_t *out, size_t cap);
bool load_option_starts(const uint8_t *opt, size_t len, const uint8_t *guid, const uint16_t *file, size_t n);
size_t load_option_build(uint8_t *out, size_t cap, const uint8_t *hd, const uint16_t *file, size_t n);
size_t load_option_order(const uint8_t *old, size_t len, uint16_t num, uint32_t after, uint8_t *out, size_t cap);

static int failures;

#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (!(cond)) {                                                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                        \
            printf(__VA_ARGS__);                                                                               \
            printf("\n");                                                                                      \
            failures++;                                                                                        \
        }                                                                                                      \
    } while (0)

static const uint8_t GUID_A[16] = {0x67, 0x9c, 0x47, 0x98, 0x29, 0xea, 0xe9, 0x40,
                                   0x9f, 0x80, 0xc2, 0xa3, 0x8f, 0x9e, 0x64, 0x82};
static const uint8_t GUID_B[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                   0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00};

/* A path being made: nodes appended in order. */
struct path {
    uint8_t b[512];
    size_t n;
};

static void node(struct path *p, uint8_t type, uint8_t sub, const uint8_t *body, size_t len)
{
    size_t whole = 4 + len;
    p->b[p->n] = type;
    p->b[p->n + 1] = sub;
    p->b[p->n + 2] = (uint8_t)whole;
    p->b[p->n + 3] = (uint8_t)(whole >> 8);
    if (len)
        memcpy(p->b + p->n + 4, body, len);
    p->n += whole;
}

/* The controller's nodes, as firmware puts them before a disk's: ACPI
 * PciRoot, PCI device, and SATA (or USB, for removable). */
static void controller(struct path *p, bool usb)
{
    uint8_t acpi[8] = {0xd0, 0x41, 0x03, 0x0a, 0, 0, 0, 0};
    uint8_t pci[2] = {0, 0x1f};
    uint8_t sata[6] = {0};
    uint8_t usbn[2] = {1, 0};
    node(p, 2, 1, acpi, sizeof(acpi));
    node(p, 1, 1, pci, sizeof(pci));
    if (usb)
        node(p, 3, 5, usbn, sizeof(usbn));
    else
        node(p, 3, 18, sata, sizeof(sata));
}

static void hd(struct path *p, const uint8_t guid[16], uint8_t mbr_type)
{
    uint8_t body[38] = {0};
    body[0] = 5;                    /* partition number */
    body[4] = 0x00; body[5] = 0x68; body[6] = 0x0a; /* start LBA 681984 */
    body[12] = 0x00; body[13] = 0x00; body[14] = 0x02; /* 131072 sectors */
    memcpy(body + 20, guid, 16);
    body[36] = mbr_type;
    body[37] = mbr_type == 2 ? 2 : 1;
    node(p, 4, 1, body, sizeof(body));
}

static void file(struct path *p, const char *name)
{
    uint8_t body[256];
    size_t n = strlen(name);
    for (size_t i = 0; i <= n; i++) {
        body[2 * i] = (uint8_t)name[i];
        body[2 * i + 1] = 0;
    }
    node(p, 4, 4, body, 2 * (n + 1));
}

static void end(struct path *p)
{
    node(p, 0x7f, 0xff, NULL, 0);
}

static size_t wide(uint16_t *out, const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++)
        out[i] = (uint8_t)s[i];
    return n;
}

static bool text_is(const uint16_t *t, size_t n, const char *s)
{
    if (n != strlen(s))
        return false;
    for (size_t i = 0; i < n; i++)
        if (t[i] != (uint8_t)s[i])
            return false;
    return true;
}

static void test_paths(void)
{
    struct path p = {0};
    controller(&p, false);
    hd(&p, GUID_A, 2);
    file(&p, "\\EFI\\BOOT\\BOOTX64.EFI");
    end(&p);
    CHECK(load_option_path_length(p.b, sizeof(p.b)) == p.n, "the whole path: %zu, not %zu",
          load_option_path_length(p.b, sizeof(p.b)), p.n);
    CHECK(load_option_path_length(p.b, p.n - 1) == 0, "a path cut before its end node is refused");
    struct path bad = p;
    bad.b[2] = 3; /* the first node shorter than its header */
    bad.b[3] = 0;
    CHECK(load_option_path_length(bad.b, sizeof(bad.b)) == 0, "a node shorter than its header is refused");

    uint8_t node42[42];
    memset(node42, 0, sizeof(node42));
    CHECK(load_option_disk(p.b, p.n, node42) == 1, "a GPT partition on SATA is a fixed disk's");
    CHECK(node42[0] == 4 && node42[1] == 1 && node42[2] == 42 && memcmp(node42 + 24, GUID_A, 16) == 0,
          "the hard-drive node is handed back whole");

    struct path u = {0};
    controller(&u, true);
    hd(&u, GUID_A, 2);
    end(&u);
    CHECK(load_option_disk(u.b, u.n, node42) == 2, "a GPT partition behind USB is removable");

    struct path m = {0};
    controller(&m, false);
    hd(&m, GUID_A, 1);
    end(&m);
    CHECK(load_option_disk(m.b, m.n, node42) == 0, "an MBR partition is not one");
    struct path none = {0};
    controller(&none, false);
    end(&none);
    CHECK(load_option_disk(none.b, none.n, node42) == 0, "a whole disk is not one");

    uint16_t t[64];
    size_t n = load_option_file(p.b, p.n, t, 64);
    CHECK(text_is(t, n, "\\EFI\\BOOT\\BOOTX64.EFI"), "the file of a one-node path");
    struct path two = {0};
    file(&two, "\\EFI\\BOOT");
    file(&two, "BOOTX64.EFI");
    end(&two);
    n = load_option_file(two.b, two.n, t, 64);
    CHECK(text_is(t, n, "\\EFI\\BOOT\\BOOTX64.EFI"), "two file nodes, joined by a backslash");
    CHECK(load_option_file(p.b, p.n, t, 10) == 0, "a name longer than the room is refused");
    CHECK(load_option_file(none.b, none.n, t, 64) == 0, "no file node, no file");
}

static void test_options(void)
{
    struct path p = {0};
    controller(&p, false);
    hd(&p, GUID_A, 2);
    end(&p);
    uint8_t node42[42];
    CHECK(load_option_disk(p.b, p.n, node42) == 1, "the partition's node");
    uint16_t f[64];
    size_t fn = wide(f, "\\EFI\\BOOT\\BOOTX64.EFI");

    uint8_t opt[512];
    size_t len = load_option_build(opt, sizeof(opt), node42, f, fn);
    size_t paths = 42 + 4 + 2 * (fn + 1) + 4;
    CHECK(len == 6 + 16 + paths, "the option's length: %zu", len);
    CHECK(opt[0] == 1 && opt[1] == 0 && opt[2] == 0 && opt[3] == 0, "active");
    CHECK((size_t)(opt[4] | opt[5] << 8) == paths, "its device paths' length");
    const char *desc = "CosmoOS";
    bool desc_ok = opt[6 + 14] == 0 && opt[6 + 15] == 0;
    for (int i = 0; i < 7; i++)
        desc_ok = desc_ok && opt[6 + 2 * i] == (uint8_t)desc[i] && opt[7 + 2 * i] == 0;
    CHECK(desc_ok, "described CosmoOS");
    CHECK(memcmp(opt + 22, node42, 42) == 0, "the partition's node first");
    CHECK(opt[64] == 4 && opt[65] == 4, "then a file-path node");
    CHECK(opt[len - 4] == 0x7f && opt[len - 3] == 0xff && opt[len - 2] == 4 && opt[len - 1] == 0, "then the end");
    CHECK(load_option_build(opt, len - 1, node42, f, fn) == 0, "an option that does not fit is not built");

    CHECK(load_option_starts(opt, len, GUID_A, f, fn), "it starts its file from its partition");
    uint16_t lower[64];
    size_t ln = wide(lower, "\\efi\\boot\\bootx64.efi");
    CHECK(load_option_starts(opt, len, GUID_A, lower, ln), "in any case");
    CHECK(!load_option_starts(opt, len, GUID_B, f, fn), "not from another partition");
    uint16_t other[64];
    size_t on = wide(other, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    CHECK(!load_option_starts(opt, len, GUID_A, other, on), "not another file");
    CHECK(!load_option_starts(opt, len - 5, GUID_A, f, fn), "a cut option matches nothing");

    /* Another tool's entry for the same copy: the controller's nodes before
     * the partition's, another description, optional data after. */
    struct path full = {0};
    controller(&full, false);
    hd(&full, GUID_A, 2);
    file(&full, "\\EFI\\BOOT\\BOOTX64.EFI");
    end(&full);
    uint8_t o2[600] = {0};
    o2[0] = 0; /* not active: still the copy's entry */
    o2[4] = (uint8_t)full.n;
    o2[5] = (uint8_t)(full.n >> 8);
    size_t at = 6;
    const char *d2 = "UEFI OS";
    for (size_t i = 0; i <= strlen(d2); i++, at += 2)
        o2[at] = (uint8_t)d2[i];
    memcpy(o2 + at, full.b, full.n);
    at += full.n;
    memcpy(o2 + at, "data", 4);
    at += 4;
    CHECK(load_option_starts(o2, at, GUID_A, f, fn), "another tool's entry for the copy is the copy's");
    /* Windows' boot manager on the same partition is not. */
    struct path win = {0};
    hd(&win, GUID_A, 2);
    file(&win, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    end(&win);
    uint8_t o3[600] = {0};
    o3[0] = 1;
    o3[4] = (uint8_t)win.n;
    o3[6] = 'W';
    memcpy(o3 + 10, win.b, win.n);
    CHECK(!load_option_starts(o3, 10 + win.n, GUID_A, f, fn), "Windows' entry is not CosmoOS's");
    /* An entry for a whole disk (as firmware makes for each one) is not. */
    struct path disk = {0};
    controller(&disk, false);
    end(&disk);
    uint8_t o4[100] = {0};
    o4[4] = (uint8_t)disk.n;
    memcpy(o4 + 8, disk.b, disk.n);
    CHECK(!load_option_starts(o4, 8 + disk.n, GUID_A, f, fn), "a whole disk's entry is not a partition's");
}

static void test_order(void)
{
    uint8_t out[16];
    const uint8_t abc[] = {1, 0, 2, 0, 3, 0};
    size_t n = load_option_order(abc, sizeof(abc), 0x000b, 0x10000, out, sizeof(out));
    const uint8_t want1[] = {0x0b, 0, 1, 0, 2, 0, 3, 0};
    CHECK(n == sizeof(want1) && memcmp(out, want1, n) == 0, "the entry first, the rest as they were");
    const uint8_t has[] = {1, 0, 0x0b, 0, 2, 0};
    n = load_option_order(has, sizeof(has), 0x000b, 0x10000, out, sizeof(out));
    const uint8_t want2[] = {0x0b, 0, 1, 0, 2, 0};
    CHECK(n == sizeof(want2) && memcmp(out, want2, n) == 0, "and only once");
    n = load_option_order(abc, 0, 0x1234, 0x10000, out, sizeof(out));
    CHECK(n == 2 && out[0] == 0x34 && out[1] == 0x12, "no BootOrder: the entry alone");
    n = load_option_order(abc, sizeof(abc), 0x000b, 2, out, sizeof(out));
    const uint8_t want3[] = {1, 0, 2, 0, 0x0b, 0, 3, 0};
    CHECK(n == sizeof(want3) && memcmp(out, want3, n) == 0, "behind the entry named, the rest as they were");
    n = load_option_order(has, sizeof(has), 0x000b, 2, out, sizeof(out));
    const uint8_t want4[] = {1, 0, 2, 0, 0x0b, 0};
    CHECK(n == sizeof(want4) && memcmp(out, want4, n) == 0, "moved there, and only once");
    n = load_option_order(abc, sizeof(abc), 0x000b, 9, out, sizeof(out));
    const uint8_t want5[] = {1, 0, 2, 0, 3, 0, 0x0b, 0};
    CHECK(n == sizeof(want5) && memcmp(out, want5, n) == 0, "last when BootOrder lacks the one named");
    n = load_option_order(abc, 0, 0x000b, 9, out, sizeof(out));
    CHECK(n == 2 && out[0] == 0x0b && out[1] == 0, "no BootOrder, behind another: the entry alone");
    CHECK(load_option_order(abc, 5, 1, 0x10000, out, sizeof(out)) == 0, "an odd BootOrder is refused");
    CHECK(load_option_order(abc, sizeof(abc), 9, 0x10000, out, 7) == 0, "one that does not fit is refused");
}

int main(void)
{
    test_paths();
    test_options();
    test_order();
    if (failures) {
        printf("test_load_option: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_load_option: PASS\n");
    return 0;
}
