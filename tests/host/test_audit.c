/*
 * test_audit.c - The audit log (kernel/process/audit.cee): what a
 * record says, what is told once, how a flood is held, and what a reader
 * gets of it, whole lines in order, also after its place was written over.
 */

#include <kernel/audit_types.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/process.h>
#include <kernel/vfs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"

#define SECOND 1000000000ull
#define AUDIT_RING 16384u   /* audit.cee's RING */

static struct process g_proc;
static bool g_kernel;
static uint64_t g_now = 5 * SECOND;
static const struct chrdev_ops *g_ops;
static uint32_t g_mode;

struct process *process_current(void) { return g_kernel ? NULL : &g_proc; }
const struct credentials *cred_current(void) { return &g_proc.cred; }
uint64_t clock_now_ns(void) { return g_now; }

void *kmalloc(size_t size, unsigned flags) { return (flags & KMEM_ZERO) != 0 ? calloc(1, size) : malloc(size); }
void kfree(void *p) { free(p); }

int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    EXPECT(strcmp(path, "/dev/audit") == 0 && priv == NULL && out == NULL);
    g_ops = ops;
    g_mode = mode;
    return 0;
}

static void who(const char *name, pid_t pid, uint32_t uid, uint32_t privs)
{
    snprintf(g_proc.name, sizeof(g_proc.name), "%s", name);
    g_proc.pid = pid;
    g_proc.cred.ruid = g_proc.cred.euid = g_proc.cred.suid = uid;
    g_proc.cred.privs = privs;
}

static uint64_t g_at;
static char g_text[AUDIT_RING + 4096];

/* What the reader at g_at has not had yet. */
static const char *fresh(void)
{
    size_t n = audit_read(&g_at, g_text, sizeof(g_text) - 1);
    g_text[n] = 0;
    return g_text;
}

#define TOLD(want) EXPECT(strcmp(fresh(), want) == 0)

static void test_records(void)
{
    who("sh", 12, 0, PRIV_ALL);
    EXPECT(cred_use(PRIV_MOUNT, "mount", "/data"));
    TOLD("sh[12] uid 0: mount /data\n");
    TOLD("");
    who("mallory", 40, 1000, 0);
    EXPECT(!cred_use(PRIV_SYS_ADMIN, "set the clock", NULL));
    TOLD("mallory[40] uid 1000: set the clock: refused\n");
    who("root", 41, 0, PRIV_ALL & ~PRIV_NET);   /* uid 0 without the bit is nothing */
    EXPECT(!cred_use(PRIV_NET, "bind a port below 1024", NULL));
    TOLD("root[41] uid 0: bind a port below 1024: refused\n");

    /* A name cannot end a record or begin another. */
    who("a\nroot[1] uid 0: x\033", 42, 1000, 0);
    audit_note("mount", "/tmp/\n\x80", "refused");
    TOLD("a?root[1] uid 0: x?[42] uid 1000: mount /tmp/??: refused\n");
    char path[600];
    memset(path, 'p', sizeof(path) - 1);
    path[sizeof(path) - 1] = 0;
    who("long", 43, 0, PRIV_ALL);
    audit_note("mount", path, NULL);
    const char *line = fresh();
    EXPECT(strlen(line) == strlen("long[43] uid 0: mount ") + 96 + 1 && line[strlen(line) - 1] == '\n');

    /* Another uid taken, by a process that is it by then; the same one; and a change refused. */
    who("sshd", 50, 1000, 0);
    audit_ids(0, 0, 0);
    TOLD("sshd[50] uid 1000: took this uid, was 0\n");
    audit_ids(0, 1000, 1000);
    TOLD("");
    audit_ids(-EPERM, 1000, 1000);
    TOLD("sshd[50] uid 1000: take another uid: refused\n");
    static struct process target;
    snprintf(target.name, sizeof(target.name), "init");
    audit_signal_refused(&target);
    TOLD("sshd[50] uid 1000: signal init: refused\n");

    /* The kernel's own work is not recorded. */
    g_kernel = true;
    EXPECT(cred_use(PRIV_MOUNT, "mount", "/") == cred_has(cred_current(), PRIV_MOUNT));
    audit_note("mount", "/", NULL);
    g_kernel = false;
    TOLD("");
}

static void test_floods(void)
{
    g_now += 100 * SECOND;
    who("cosmo-install", 60, 0, PRIV_ALL);
    for (unsigned i = 0; i < 5000; i++) {
        audit_note("write the disk", "ahci0", NULL);
        g_now += SECOND / 1000;
    }
    TOLD("cosmo-install[60] uid 0: write the disk ahci0\n");
    g_now += 5 * SECOND;   /* ten seconds after the first, told again, with the count */
    audit_note("write the disk", "ahci0", NULL);
    TOLD("cosmo-install[60] uid 0: write the disk ahci0 (4999 not told before it)\n");

    /* Different acts at once: 32, and 8 more a second later. */
    g_now += 100 * SECOND;
    who("loop", 61, 1000, 0);
    char name[32];
    unsigned told = 0;
    for (unsigned i = 0; i < 1000; i++) {
        snprintf(name, sizeof(name), "/n%u", i);
        audit_note("mount", name, "refused");
    }
    for (const char *p = fresh(); *p != 0; p++)
        told += *p == '\n';
    EXPECT(told == 32);
    g_now += SECOND;
    told = 0;
    for (unsigned i = 1000; i < 2000; i++) {
        snprintf(name, sizeof(name), "/n%u", i);
        audit_note("mount", name, "refused");
    }
    const char *text = fresh();
    EXPECT(strncmp(text, "loop[61] uid 1000: mount /n1000: refused (968 not told before it)\n", 66) == 0);
    for (const char *p = text; *p != 0; p++)
        told += *p == '\n';
    EXPECT(told == 8);
    g_now += 100 * SECOND;
    audit_note("mount", "/last", "refused");
    TOLD("loop[61] uid 1000: mount /last: refused (992 not told before it)\n");
}

/* A record of a time before the last one's: two processors make one each, or their clocks differ. */
static void test_clocks(void)
{
    g_now += 100 * SECOND;
    who("ahead", 62, 0, PRIV_ALL);
    audit_note("mount", "/a", NULL);
    for (unsigned i = 0; i < 3; i++) {
        g_now -= 1 + i * SECOND;
        audit_note("mount", "/a", NULL);         /* the same act: not told again */
        who("behind", 63 + (pid_t)i, 0, PRIV_ALL);
        audit_note("mount", "/b", NULL);
        who("ahead", 62, 0, PRIV_ALL);
    }
    TOLD("ahead[62] uid 0: mount /a\nbehind[63] uid 0: mount /b (1 not told before it)\n"
         "behind[64] uid 0: mount /b (1 not told before it)\nbehind[65] uid 0: mount /b (1 not told before it)\n");
}

/* Readers with buffers of every size, behind a writer that laps the slowest. */
static void test_readers(void)
{
    g_now += 100 * SECOND;
    who("w", 70, 0, PRIV_ALL);
    uint64_t at[4] = { g_at, g_at, g_at, g_at };
    unsigned next[4] = { 0 }, lost[4] = { 0 };
    static const size_t room[4] = { 192, 300, 1000, AUDIT_RING + 200 };
    static char buf[AUDIT_RING + 201];
    unsigned seed = 1;
    char name[80];
    const unsigned records = 20000;
    for (unsigned i = 0; i <= records; i++) {
        if (i < records) {
            memset(name, 'x', sizeof(name));
            snprintf(name + i % 60, sizeof(name) - i % 60, " %u.", i);
            audit_note("n", name, NULL);
            g_now += SECOND / 4;
        }
        for (unsigned r = 0; r < 4; r++) {
            seed = seed * 1103515245u + 12345u;
            if (i < records && (seed >> 16) % (r == 3 ? 700 : 3) != 0)
                continue;
            size_t n;
            while ((n = audit_read(&at[r], buf, room[r])) != 0) {
                EXPECT(n <= room[r] && buf[n - 1] == '\n');
                buf[n] = 0;
                for (char *line = buf; *line != 0;) {
                    char *end = strchr(line, '\n');
                    *end = 0;
                    if (strstr(line, "older records are lost") != NULL) {
                        lost[r]++;
                        next[r] = ~0u;
                    } else {
                        const char *num = strchr(strchr(line, 'n'), ' ');
                        while (*num == ' ' || *num == 'x')
                            num++;
                        unsigned v = (unsigned)strtoul(num, NULL, 10);
                        EXPECT(next[r] == ~0u || v == next[r]);
                        next[r] = v + 1;
                    }
                    line = end + 1;
                }
                if (i < records)
                    break;
            }
        }
    }
    for (unsigned r = 0; r < 4; r++)
        EXPECT(next[r] == records);
    EXPECT(lost[3] > 0);
    g_at = at[0];
}

static void test_device(void)
{
    audit_init();
    EXPECT(g_mode == 0400 && g_ops != NULL && g_ops->open_priv == PRIV_SYS_ADMIN);
    struct file f = { 0 }, g = { 0 };
    static char buf[AUDIT_RING + 4096];
    EXPECT(g_ops->open(NULL, &f) == 0 && g_ops->open(NULL, &g) == 0);
    EXPECT(g_ops->read_file(NULL, &f, 0, buf, 191) == -EINVAL);
    EXPECT(g_ops->write_file(NULL, &f, 0, buf, 10) == -EINVAL);
    EXPECT(g_ops->read_file(NULL, &f, 0, buf, sizeof(buf)) > 0);
    EXPECT(g_ops->read_file(NULL, &f, 0, buf, sizeof(buf)) == 0);
    EXPECT(g_ops->read_file(NULL, &g, 0, buf, 1000) > 0);   /* a place of its own */
    g_ops->release(NULL, &f);
    g_ops->release(NULL, &g);
}

static const struct host_test tests[] = {
    { "audit records", test_records },
    { "audit floods", test_floods },
    { "audit clocks", test_clocks },
    { "audit readers", test_readers },
    { "audit device", test_device },
};

int main(void) { return harness_run(tests, sizeof(tests) / sizeof(tests[0])); }
