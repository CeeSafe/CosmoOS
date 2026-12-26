/*
 * test_sysfs.c - /sys (kernel-services/filesystem/sysfs/sysfs.c) on the host.
 * The machine is the test's: three processors of which one is off, two
 * interfaces, two disks with three partitions, two PCI devices, and a firmware
 * that says four things of it, or nothing.
 *
 *   texts   what each kind of file says, to the byte
 *   walk    the whole tree from its root: every name a listing gives is found
 *           and is what the listing said, a listing goes on wherever its
 *           reader stopped, `..` leads back, every file reads the same whole
 *           and in pieces
 *   gone    a device that has left is -ENODEV to who holds its files, and in
 *           no listing
 *   tpm     its version and registers where there is one
 *   dmi     what the firmware says, who may read it, its tables whole; a
 *           machine whose firmware says nothing has none of it
 *   memory  each allocation failing in turn
 *
 * Every vnode and allocation is given back.
 */

#include "harness.h"

#include <drivers/pci.h>
#include <kernel/device.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/netif.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/vfs.h>
#include <uapi/cosmo/blkctl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int sysfs_init(void);
bool blkctl_device(unsigned i, struct cosmo_blkctl_dev *out);

static struct fs_type *g_fs;
static int g_fail_in = -1;
static long g_live;

int vfs_register_fs(struct fs_type *fs) { g_fs = fs; return 0; }
static bool fail_now(void) { return g_fail_in >= 0 && g_fail_in-- == 0; }

void *kzalloc(size_t size)
{
    if (fail_now())
        return NULL;
    g_live++;
    return calloc(1, size);
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}

struct vnode *vnode_alloc(struct mount *mnt, uint64_t ino)
{
    if (fail_now())
        return NULL;
    struct vnode *v = calloc(1, sizeof(*v));
    v->mnt = mnt;
    v->ino = ino;
    v->obj.refcount = 1;
    g_live++;
    return v;
}
void kobject_get(struct kobject *obj) { obj->refcount++; }
static void put(struct vnode *vn)
{
    if (--vn->obj.refcount == 0) {
        vn->ops->evict(vn);
        g_live--;
        free(vn);
    }
}

/* ---- the machine ---- */

unsigned cpu_count(void) { return 3; }
bool cpu_online(unsigned cpu) { return cpu != 1; }
void pmm_get_stats(struct pmm_stats *s) { memset(s, 0, sizeof(*s)); s->total_pages = 1000; s->free_pages = 250; }

static struct netif_info g_if[2] = {
    { .name = "lo", .index = 1, .flags = NETIF_UP | NETIF_LOOPBACK, .mtu = 65535 },
    { .name = "eth0", .index = 4, .flags = 0, .mtu = 1400, .mac = { 0x52, 0x54, 0, 0x12, 0xab, 0xff } },
};
static unsigned g_nif = 2;
unsigned netif_list(struct netif_info *out, unsigned max)
{
    memcpy(out, g_if, sizeof(*out) * (g_nif < max ? g_nif : max));
    return g_nif;
}
bool netif_info_by_name(const char *name, struct netif_info *out)
{
    for (unsigned i = 0; i < g_nif; i++)
        if (strcmp(g_if[i].name, name) == 0) {
            *out = g_if[i];
            return true;
        }
    return false;
}

static const struct cosmo_blkctl_dev g_blk[5] = {
    { .name = "vda", .sectors = 2000, .sector_size = 4096, .flags = COSMO_BLKCTL_RDONLY },
    { .name = "vda1", .disk = "vda", .sectors = 10, .sector_size = 4096, .flags = COSMO_BLKCTL_PART, .start = 34, .index = 1 },
    { .name = "nvme0n1", .sectors = 5000, .sector_size = 512 },
    { .name = "nvme0n1p2", .disk = "nvme0n1", .sectors = 100, .sector_size = 512, .flags = COSMO_BLKCTL_PART, .start = 2048, .index = 2 },
    { .name = "nvme0n1p7", .disk = "nvme0n1", .sectors = 9, .sector_size = 512, .flags = COSMO_BLKCTL_PART, .start = 4096, .index = 7 },
};
static unsigned g_nblk = 5;
bool blkctl_device(unsigned i, struct cosmo_blkctl_dev *out)
{
    if (i >= g_nblk)
        return false;
    *out = g_blk[i];
    return true;
}

/* The disk's file in /dev has the number: here its place, from 40 up. */
uint64_t disk_nodes_number(const char *name)
{
    for (unsigned i = 0; i < g_nblk; i++)
        if (strcmp(g_blk[i].name, name) == 0)
            return 259ull << 32 | (40 + i);
    return 259ull << 32;
}

static struct device_driver g_driver = { .name = "ahci" };
static struct pci_device g_pci[2] = {
    { .bus = 0, .slot = 2, .func = 0, .vendor = 0x8086, .device = 0x1237, .class = 6 },
    { .dev = { .driver = &g_driver }, .bus = 3, .slot = 31, .func = 7, .vendor = 0x1af4, .device = 0x000a,
      .subsys_vendor = 0x1af4, .subsys_id = 0x1100, .class = 1, .subclass = 6, .prog_if = 1, .revision = 2 },
};
static unsigned g_npci = 2;
static struct bus_type g_bus;
struct bus_type *bus_find(const char *name) { return strcmp(name, "pci") == 0 ? &g_bus : NULL; }
int device_for_each(struct bus_type *bus, int (*fn)(struct device *dev, void *arg), void *arg)
{
    EXPECT(bus == &g_bus);
    for (unsigned i = 0; i < g_npci; i++) {
        int rc = fn(&g_pci[i].dev, arg);
        if (rc != 0)
            return rc;
    }
    return 0;
}
uint32_t pci_cfg_read32(const struct pci_device *p, uint16_t off) { return (uint32_t)p->vendor << 16 | off; }

/* What the firmware says (drivers/acpi/smbios.cee has its own test). */
static const struct { const char *name, *text; bool secret; } g_field[4] = {
    { "board_name", "B 1", false }, { "chassis_asset_tag", NULL, false }, { "product_serial", "s-1", true }, { "sys_vendor", "", false },
};
static bool g_dmi;
static uint8_t g_entry[24], g_table[5000];
const char *smbios_field_name(uint32_t i) { return i < 4 ? g_field[i].name : NULL; }
bool smbios_field_secret(uint32_t i) { return g_field[i].secret; }
int32_t smbios_field_text(uint32_t i, uint8_t *out, size_t room)
{
    if (!g_dmi || i >= 4 || g_field[i].text == NULL)
        return -1;
    size_t n = strlen(g_field[i].text);
    memcpy(out, g_field[i].text, n < room ? n : room);
    return (int32_t)(n < room ? n : room);
}
size_t smbios_raw(bool entry, const uint8_t **at)
{
    *at = entry ? g_entry : g_table;
    return !g_dmi ? 0 : entry ? sizeof(g_entry) : sizeof(g_table);
}

/* The TPM's registers (drivers/acpi/tpm.cee has its own test). */
static bool g_tpm, g_tpm_dumb;
bool tpm_there(void) { return g_tpm; }
bool tpm_register(uint32_t i, uint8_t *out)
{
    EXPECT(g_tpm && i < 24);
    for (unsigned b = 0; b < 32; b++)
        out[b] = (uint8_t)(b * 9 + i);
    return !g_tpm_dumb;
}

/* ---- */

static struct mount g_mnt;

/* The vnode at `path` ("a/b/c"), or the errno. */
static int find(const char *path, struct vnode **out)
{
    struct vnode *v = g_mnt.root;
    vnode_get(v);
    while (*path) {
        size_t n = strcspn(path, "/");
        struct vnode *next = NULL;
        int rc = v->ops->lookup(v, path, n, &next);
        put(v);
        if (rc != 0)
            return rc;
        v = next;
        path += n + (path[n] == '/');
    }
    *out = v;
    return 0;
}

static int64_t reads(struct vnode *v, char *buf, size_t len) { return v->ops->read_file(v, NULL, 0, buf, len); }

static void says(const char *path, const char *want)
{
    char got[4096] = "";
    struct vnode *v;
    int rc = find(path, &v);
    EXPECT(rc == 0);
    if (rc != 0) {
        printf("no %s\n", path);
        return;
    }
    int64_t n = reads(v, got, sizeof(got) - 1);
    if (n < 0 || strcmp(got, want) != 0)
        printf("%s: \"%s\", expected \"%s\"\n", path, got, want);
    EXPECT(n == (int64_t)strlen(want) && strcmp(got, want) == 0);
    EXPECT(v->type == VNODE_REG && v->mode == 0444);
    put(v);
}

static void test_texts(void)
{
    says("devices/system/cpu/online", "0,2\n");
    says("devices/system/cpu/possible", "0-2\n");
    says("devices/system/cpu/offline", "\n");
    says("devices/system/cpu/cpu2/topology/core_id", "2\n");
    says("devices/system/cpu/cpu2/topology/thread_siblings", "4\n");
    says("devices/system/cpu/cpu2/topology/package_cpus", "5\n");
    says("devices/system/node/node0/cpulist", "0,2\n");
    says("devices/system/node/node0/meminfo", "Node 0 MemTotal: 4000 kB\nNode 0 MemFree: 1000 kB\n");
    says("kernel/mm/transparent_hugepage/hpage_pmd_size", "2097152\n");
    says("class/net/lo/flags", "0x9\n");
    says("class/net/lo/operstate", "unknown\n");
    says("class/net/eth0/address", "52:54:00:12:ab:ff\n");
    says("class/net/eth0/operstate", "down\n");
    says("class/net/eth0/flags", "0x1002\n");
    says("class/net/eth0/uevent", "INTERFACE=eth0\nIFINDEX=4\n");
    g_if[1].stats.tx_bytes = 1234567890123ull;
    says("class/net/eth0/statistics/tx_bytes", "1234567890123\n");
    says("block/vda/size", "16000\n");
    says("block/vda/ro", "1\n");
    says("block/vda/queue/logical_block_size", "4096\n");
    says("block/vda/vda1/start", "272\n");
    says("class/block/nvme0n1p7/partition", "7\n");
    says("block/nvme0n1/dev", "259:42\n");
    says("block/nvme0n1/uevent", "MAJOR=259\nMINOR=42\nDEVNAME=nvme0n1\nDEVTYPE=disk\n");
    says("block/nvme0n1/nvme0n1p2/uevent", "MAJOR=259\nMINOR=43\nDEVNAME=nvme0n1p2\nDEVTYPE=partition\nPARTN=2\n");
    says("bus/pci/devices/0000:03:1f.7/device", "0x000a\n");
    says("bus/pci/devices/0000:03:1f.7/class", "0x010601\n");
    says("bus/pci/devices/0000:03:1f.7/uevent",
         "DRIVER=ahci\nPCI_CLASS=10601\nPCI_ID=1AF4:000A\nPCI_SUBSYS_ID=1AF4:1100\nPCI_SLOT_NAME=0000:03:1f.7\n");
    static const char *const none[] = { "nothing", "class/net/eth1", "block/vda1", "block/vda/nvme0n1p2", "class/net/lo/size",
                                        "bus/pci/devices/0000:03:1f.6", "devices/system/cpu/cpu3", "block/vda/start", "blocks", "bloc" };
    struct vnode *v;
    for (unsigned i = 0; i < sizeof(none) / sizeof(none[0]); i++)
        EXPECT(find(none[i], &v) == -ENOENT);
    char cfg[300];
    EXPECT(find("bus/pci/devices/0000:00:02.0/config", &v) == 0 && v->size == 256 && reads(v, cfg, 300) == 256);
    EXPECT((uint8_t)cfg[4] == 4 && (uint8_t)cfg[6] == 0x86 && (uint8_t)cfg[7] == 0x80);
    put(v);
}

/* What one listing gives, the reader stopping after every `stop` names. */
struct listing { unsigned n, stop, left; struct { char name[32]; uint64_t ino; int type; } e[64]; };

static int take(void *arg, const char *name, size_t len, uint64_t ino, enum vnode_type type)
{
    struct listing *l = arg;
    if (l->stop != 0 && l->left-- == 0)
        return 1;
    EXPECT(l->n < 64 && len > 0 && len < 32 && name[len] == '\0');
    memcpy(l->e[l->n].name, name, len + 1);
    l->e[l->n].ino = ino;
    l->e[l->n++].type = (int)type;
    return 0;
}

static unsigned g_dirs, g_files;

static void walk(struct vnode *dir, struct vnode *up, int depth)
{
    static struct listing lists[8];
    struct listing *l = &lists[depth], again;
    uint64_t pos = 0;
    EXPECT(depth < 8 && dir->type == VNODE_DIR && dir->mode == 0555);
    *l = (struct listing){ 0 };
    EXPECT(dir->ops->readdir(dir, &pos, take, l) == 0);
    for (unsigned stop = 1; stop < 4; stop++) {
        again = (struct listing){ .stop = stop };
        pos = 0;
        do {
            again.left = stop;
        } while (dir->ops->readdir(dir, &pos, take, &again) != 0);
        EXPECT(again.n == l->n && memcmp(again.e, l->e, sizeof(l->e)) == 0);
    }
    EXPECT(l->n >= 2 && strcmp(l->e[0].name, ".") == 0 && l->e[0].ino == dir->ino);
    EXPECT(strcmp(l->e[1].name, "..") == 0 && l->e[1].ino == up->ino);
    struct vnode *v = NULL;
    EXPECT(dir->ops->lookup(dir, "..", 2, &v) == 0 && v->ino == up->ino);
    put(v);
    g_dirs++;
    for (unsigned i = 2; i < l->n; i++) {
        for (unsigned k = 0; k < i; k++)
            EXPECT(strcmp(l->e[i].name, l->e[k].name) != 0);
        int rc = dir->ops->lookup(dir, l->e[i].name, strlen(l->e[i].name), &v);
        EXPECT(rc == 0 && v->ino == l->e[i].ino && (int)v->type == l->e[i].type);
        if (rc != 0)
            continue;
        if (v->type == VNODE_DIR) {
            walk(v, dir, depth + 1);
        } else {
            static char all[8192], piece[8192];
            int64_t n = reads(v, all, sizeof(all)), at = 0, got;
            EXPECT(n > 0 && n <= 5000 && (all[n - 1] == '\n' || (uint64_t)n == v->size));
            while ((got = v->ops->read_file(v, NULL, (uint64_t)at, piece + at, 7)) > 0)
                at += got;
            EXPECT(got == 0 && at == n && memcmp(all, piece, (size_t)n) == 0);
            EXPECT(v->ops->read_file(v, NULL, ~0ull, piece, 7) == 0);
            g_files++;
        }
        put(v);
    }
}

static void test_walk(void)
{
    g_dirs = g_files = 0;
    /* class/block lists a disk's partitions too; above one is its disk, so that directory is walked by its names alone. */
    struct vnode *v;
    unsigned kept = g_nblk;
    g_nblk = 0;
    walk(g_mnt.root, g_mnt.root, 0);
    unsigned dirs = g_dirs, files = g_files;
    g_nblk = kept;
    EXPECT(find("block", &v) == 0);
    walk(v, g_mnt.root, 1);
    put(v);
    EXPECT(dirs == 32 && files == 113);
    if (dirs != 32 || files != 113)
        printf("%u directories, %u files\n", dirs, files);
    EXPECT(g_dirs == dirs + 1 + 2 + 2 + 3 && g_files == files + 2 * (4 + 1 + 4) + 3 * 6);
    struct listing l = { 0 };
    uint64_t pos = 0;
    EXPECT(find("class/block", &v) == 0 && v->ops->readdir(v, &pos, take, &l) == 0 && l.n == 2 + 5);
    put(v);
}

static void test_gone(void)
{
    struct vnode *net, *blk = NULL, *pci;
    char b[64];
    EXPECT(find("class/net/eth0/mtu", &net) == 0 && find("block/nvme0n1/nvme0n1p7/size", &blk) == 0);
    EXPECT(find("bus/pci/devices/0000:03:1f.7/config", &pci) == 0);
    g_nif = 1, g_nblk = 4, g_npci = 1;
    EXPECT(reads(net, b, 64) == -ENODEV && reads(blk, b, 64) == -ENODEV && reads(pci, b, 64) == -ENODEV);
    put(net), put(blk), put(pci);
    EXPECT(find("class/net/eth0", &net) == -ENOENT && find("bus/pci/devices/0000:03:1f.7", &pci) == -ENOENT);
    g_nif = 2, g_nblk = 5, g_npci = 2;
}

static void test_dmi(void)
{
    static char b[8192];
    struct vnode *v;
    EXPECT(find("class/dmi", &v) == -ENOENT && find("firmware/dmi", &v) == -ENOENT);
    g_dmi = true;
    for (unsigned i = 0; i < sizeof(g_table); i++)
        g_table[i] = (uint8_t)(i * 7 + i / 256);
    memcpy(g_entry, "_SM3_", 5);
    says("class/dmi/id/board_name", "B 1\n");
    says("class/dmi/id/sys_vendor", "\n");   /* said, and empty */
    EXPECT(find("class/dmi/id/chassis_asset_tag", &v) == -ENOENT && find("class/dmi/id/bios_date", &v) == -ENOENT);
    EXPECT(find("class/dmi/id/product_serial", &v) == 0 && v->mode == 0400 && reads(v, b, 64) == 4 && memcmp(b, "s-1\n", 4) == 0);
    put(v);
    EXPECT(find("firmware/dmi/tables/smbios_entry_point", &v) == 0 && v->mode == 0400 && v->size == 24);
    EXPECT(reads(v, b, 64) == 24 && memcmp(b, g_entry, 24) == 0);
    put(v);
    EXPECT(find("firmware/dmi/tables/DMI", &v) == 0 && v->mode == 0400 && v->size == 5000);
    EXPECT(reads(v, b, sizeof(b)) == 5000 && memcmp(b, g_table, 5000) == 0);
    EXPECT(v->ops->read_file(v, NULL, 4990, b, 64) == 10 && memcmp(b, g_table + 4990, 10) == 0);
    put(v);
    unsigned kept = g_nblk;
    g_nblk = 0;
    g_dirs = g_files = 0;
    walk(g_mnt.root, g_mnt.root, 0);
    EXPECT(g_dirs == 32 + 4 && g_files == 113 + 3 + 2);
    g_nblk = kept;
    g_dmi = false;
}

static void test_tpm(void)
{
    char b[80];
    struct vnode *v;
    EXPECT(find("class/tpm", &v) == -ENOENT);
    g_tpm = true;
    says("class/tpm/tpm0/tpm_version_major", "2\n");
    says("class/tpm/tpm0/pcr-sha256/0", "0009121B242D363F48515A636C757E879099A2ABB4BDC6CFD8E1EAF3FC050E17\n");
    says("class/tpm/tpm0/pcr-sha256/23", "172029323B444D565F68717A838C959EA7B0B9C2CBD4DDE6EFF8010A131C252E\n");
    EXPECT(find("class/tpm/tpm0/pcr-sha256/24", &v) == -ENOENT && find("class/tpm/tpm0/pcr-sha256/00", &v) == -ENOENT);
    EXPECT(find("class/tpm/tpm0/pcr-sha256/9", &v) == 0 && v->mode == 0444);
    g_tpm_dumb = true;
    EXPECT(reads(v, b, sizeof(b)) == -ENODEV);
    g_tpm_dumb = false;
    put(v);
    unsigned kept = g_nblk;
    g_nblk = 0;
    g_dirs = g_files = 0;
    walk(g_mnt.root, g_mnt.root, 0);
    EXPECT(g_dirs == 32 + 3 && g_files == 113 + 25);
    g_nblk = kept;
    g_tpm = false;
}

static void test_memory(void)
{
    char b[64];
    int k = 0;
    for (;; k++) {
        struct vnode *v = NULL;
        g_fail_in = k;
        int rc = find("class/net/eth0/mtu", &v);
        int64_t n = rc == 0 ? reads(v, b, 64) : rc;
        bool ran_out = g_fail_in < 0;
        g_fail_in = -1;
        if (rc == 0)
            put(v);
        EXPECT(ran_out ? n == -ENOMEM || n == -ENOENT : n == 5);   /* 1400 */
        if (!ran_out)
            break;
    }
    EXPECT(k > 8);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "texts", test_texts }, { "walk", test_walk }, { "gone", test_gone }, { "dmi", test_dmi }, { "tpm", test_tpm }, { "memory", test_memory },
    };
    EXPECT(sysfs_init() == 0 && g_fs != NULL && strcmp(g_fs->name, "sysfs") == 0);
    EXPECT(g_fs->mount(g_fs, (struct blkdev *)&g_mnt, 0, &g_mnt) == -EINVAL);
    EXPECT(g_fs->mount(g_fs, NULL, 0, &g_mnt) == 0 && (g_mnt.root->flags & VNODE_PINNED));
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    EXPECT(g_mnt.root->obj.refcount == 1 && g_fs->unmount(&g_mnt) == 0);
    put(g_mnt.root);
    if (g_live != 0) {
        printf("%ld allocations left\n", g_live);
        rc = 1;
    }
    return rc;
}
