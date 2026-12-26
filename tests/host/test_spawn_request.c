/*
 * test_spawn_request.c - SYS_spawn's request (kernel/syscall/procs.cee) on the host: what is checked is what is used,
 * whatever another thread writes to the request meanwhile (backlog SEC-14). The caller's memory is an array here, and it
 * changes after every read of it.
 */

#include "harness.h"

#include <kernel/audit_types.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/process.h>
#include <kernel/string.h>
#include <kernel/syscall.h>
#include <kernel/uaccess.h>
#include <uapi/cosmo/syscall.h>

/* The C library's headers are not included: their pid_t is not the kernel's. */
void *calloc(size_t n, size_t size);
void free(void *p);
void abort(void) __attribute__((noreturn));

#define SIZE_V1 offsetof(struct cosmo_spawn, root)
#define SIZE_V2 offsetof(struct cosmo_spawn, pgid)
#define SIZE_V3 offsetof(struct cosmo_spawn, priv_drop)
#define PATH_AT 0x5000u   /* where the caller's strings are */

static struct cosmo_spawn g_user;       /* the caller's request, at user address 0x1000 */
static size_t g_size;                   /* how much of it the caller has */
static unsigned g_reads[sizeof(g_user)];   /* how often each byte of it was read */
static uint32_t g_then;                 /* what its flags are after a read */
static struct {
    unsigned calls;
    uint32_t flags, drop;
    int pgid;
} g_made;

int copy_from_user(void *dst, uint64_t src, size_t n)
{
    static const uint64_t words[2] = { PATH_AT, 0 };   /* argv: one string */
    if (src >= 0x1000 && src < 0x1000 + sizeof(g_user)) {
        size_t at = src - 0x1000;
        if (at + n > g_size)
            return -EFAULT;
        memcpy(dst, (const char *)&g_user + at, n);
        for (size_t i = 0; i < n; i++)
            g_reads[at + i]++;
        g_user.flags = g_then;
        return 0;
    }
    if (src >= 0x2000 && src + n <= 0x2000 + sizeof(words)) {
        memcpy(dst, (const char *)words + (src - 0x2000), n);
        return 0;
    }
    return -EFAULT;
}

int strncpy_from_user(char *dst, uint64_t src, size_t max)
{
    if (src != PATH_AT || max < 3)
        return -EFAULT;
    memcpy(dst, "/x", 3);
    return 2;
}

/* SYS_kill's, which nothing here calls: the audit log's own test has it. */
bool cred_use(uint32_t priv, const char *what, const char *on)
{
    (void)priv, (void)what, (void)on;
    return false;
}

void audit_signal_refused(const struct process *target) { (void)target; }

int process_spawn(const char *path, const char *const argv[], const char *const envp[],
                  const struct process_handle_map *handles, unsigned nr_handles, const char *cwd, const char *root,
                  bool new_domain, bool new_mountns, bool new_utsns, const struct process_spawn_cred *cred,
                  bool set_pgid, pid_t pgid, bool new_session, bool foreground, uint32_t priv_drop, pid_t *pid_out)
{
    (void)argv, (void)envp, (void)handles, (void)cwd;
    EXPECT(path[0] == '/' && nr_handles == 0);
    g_made.calls++;
    g_made.flags = (new_domain ? COSMO_SPAWN_NEWDOMAIN : 0) | (new_mountns ? COSMO_SPAWN_NEWMOUNTNS : 0) |
                   (new_utsns ? COSMO_SPAWN_NEWUTSNS : 0) | (cred != NULL ? COSMO_SPAWN_SETCRED : 0) |
                   (set_pgid ? COSMO_SPAWN_SETPGID : 0) | (new_session ? COSMO_SPAWN_SETSID : 0) |
                   (foreground ? COSMO_SPAWN_FOREGROUND : 0) | (root != NULL ? COSMO_SPAWN_SETROOT : 0) |
                   (priv_drop != 0 ? COSMO_SPAWN_DROPPRIV : 0);
    g_made.pgid = (int)pgid;
    g_made.drop = priv_drop;
    *pid_out = 7;
    return 0;
}

/* The caller has the machine's numbers. */
uint32_t pid_meant(uint32_t n)
{
    return n;
}
uint32_t pid_shown(uint32_t n)
{
    return n;
}

void *kzalloc(size_t size)
{
    return calloc(1, size);
}

void kfree(void *p)
{
    free(p);
}

/* The rest of the file's calls, which these tests do not make. */
#define STR2(x) #x
#define STR(x) STR2(x)
#define UNUSED(name)                                                          \
    void unused_##name(void) __asm__(STR(__USER_LABEL_PREFIX__) #name);       \
    void unused_##name(void)                                                  \
    {                                                                         \
        abort();                                                              \
    }
UNUSED(aio_ring_create)
UNUSED(aio_ring_from_kobject)
UNUSED(aio_submit)
UNUSED(aio_wait)
UNUSED(copy_to_user)
UNUSED(cred_current)
UNUSED(domain_sees)
UNUSED(exec_args_alloc)
UNUSED(exec_args_copy)
UNUSED(exec_args_free)
UNUSED(file_from_kobject)
UNUSED(file_stat)
UNUSED(handle_close)
UNUSED(handle_get)
UNUSED(handle_install)
UNUSED(handle_install_at)
UNUSED(handle_lookup)
UNUSED(klog_copy)
UNUSED(kmalloc)
UNUSED(kobject_io_of)
UNUSED(kobject_put)
UNUSED(pipe_create)
UNUSED(process_chdir)
UNUSED(process_current)
UNUSED(process_execve)
UNUSED(process_find_thread)
UNUSED(process_getpgid)
UNUSED(process_group_next)
UNUSED(process_info)
UNUSED(process_number_in)
UNUSED(pid_own)
UNUSED(process_lookup)
UNUSED(process_may_signal)
UNUSED(process_wait_child)
UNUSED(signal_send)
UNUSED(signal_send_thread)
UNUSED(syscall_filter_install)
UNUSED(timer_obj_create)
UNUSED(user_range_ok)
UNUSED(utsns_current)
UNUSED(utsns_gethostname)
UNUSED(utsns_sethostname)

/* One call with `flags`, which are `then` after each read, by a caller that has `size` bytes. */
static int64_t spawn_with(uint32_t flags, uint32_t then, size_t size)
{
    struct syscall_args a = { .a = { 0x1000 } };
    memset(&g_user, 0, sizeof(g_user));
    uint64_t words[2] = { PATH_AT, 0x2000 };
    memcpy(&g_user, words, sizeof(words));   /* path, argv */
    memcpy((char *)&g_user + offsetof(struct cosmo_spawn, root), words, sizeof(words[0]));
    g_user.flags = flags;
    g_user.pgid = 5;
    g_user.priv_drop = COSMO_PRIV_NET;
    g_size = size;
    g_then = then;
    memset(g_reads, 0, sizeof(g_reads));
    memset(&g_made, 0, sizeof(g_made));
    return sys_spawn(&a);
}

static bool allowed(uint32_t f)
{
    return !((f & COSMO_SPAWN_SETSID) && (f & COSMO_SPAWN_SETPGID)) &&
           !((f & COSMO_SPAWN_FOREGROUND) && !(f & COSMO_SPAWN_SETPGID));
}

static size_t wanted(uint32_t f)
{
    return f & COSMO_SPAWN_DROPPRIV ? sizeof(struct cosmo_spawn)
         : f & COSMO_SPAWN_SETPGID  ? SIZE_V3
         : f & COSMO_SPAWN_SETROOT  ? SIZE_V2
                                    : SIZE_V1;
}

/* The flags the child is made with, of those process_spawn is told. */
#define TOLD (~COSMO_SPAWN_HANDLE_RIGHTS)

static void every_pair_of_flags(void)
{
    /* Every set of flags, and what a second thread makes of it: each other set of the four that a check is about, and
     * a few of the rest. */
    static const uint32_t bits[] = { COSMO_SPAWN_SETPGID, COSMO_SPAWN_SETSID, COSMO_SPAWN_FOREGROUND, COSMO_SPAWN_DROPPRIV,
                                     COSMO_SPAWN_SETROOT, COSMO_SPAWN_SETCRED, COSMO_SPAWN_NEWDOMAIN };
    const unsigned sets = 1u << (sizeof(bits) / sizeof(bits[0]));
    for (unsigned i = 0; i < sets; i++) {
        for (unsigned j = 0; j < sets; j++) {
            uint32_t f = 0, then = 0;
            for (unsigned b = 0; b < sizeof(bits) / sizeof(bits[0]); b++) {
                f |= i >> b & 1 ? bits[b] : 0;
                then |= j >> b & 1 ? bits[b] : 0;
            }
            int64_t rc = spawn_with(f, then, wanted(f));
            if (!allowed(f)) {
                EXPECT(rc == -EINVAL && g_made.calls == 0);
                continue;
            }
            EXPECT(rc == 7 && g_made.calls == 1 && g_made.flags == (f & TOLD));
            EXPECT(!(f & COSMO_SPAWN_SETPGID) || g_made.pgid == 5);
            EXPECT(!(f & COSMO_SPAWN_DROPPRIV) || g_made.drop == COSMO_PRIV_NET);
            for (size_t at = 0; at < sizeof(g_user); at++)
                EXPECT(g_reads[at] == (at < wanted(f) ? 1u : 0u));
            if (harness_failures != 0)
                return;   /* one is enough to read */
        }
    }
}

static void the_callers_size(void)
{
    /* A program built against an older header has the older struct: nothing past it is read, and a flag that needs more
     * than the caller has is a fault. */
    EXPECT(spawn_with(0, 0, SIZE_V1) == 7);
    EXPECT(spawn_with(0, 0, SIZE_V1 - 1) == -EFAULT);
    EXPECT(spawn_with(COSMO_SPAWN_SETROOT, 0, SIZE_V2) == 7);
    EXPECT(spawn_with(COSMO_SPAWN_SETROOT, 0, SIZE_V1) == -EFAULT);
    EXPECT(spawn_with(COSMO_SPAWN_SETPGID, 0, SIZE_V3 - 1) == -EFAULT);
    EXPECT(spawn_with(COSMO_SPAWN_DROPPRIV, 0, SIZE_V3) == -EFAULT);
    EXPECT(spawn_with(1u << 31, 0, sizeof(g_user)) == -EINVAL);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "every pair of flags", every_pair_of_flags },
        { "the caller's size", the_callers_size },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
