/*
 * lxbig.c - Large programs and many files (docs/compat/linux/testing.md).
 * Freestanding, and passes on Linux too, as root.
 *   program   a 40 MiB program whose code is at its end runs, and reads a
 *             word from its middle: the kernel took 16 MiB at most once
 *   space     8 GiB of address space, touched at both ends
 *   files     3000 descriptors, the last ones used, by ppoll too
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#define MACHINE 62
#else
#define N(x86, generic) generic
#define MACHINE 183
#endif
#define NR_execve N(59, 221)
#define NR_ftruncate N(77, 46)
#define NR_pwrite64 N(18, 68)

enum { MIB = 1 << 20, BASE = 0x40000000, SIZE = 40 * MIB, WORD = 16 * MIB, CODE = SIZE - 4096 };

static const char big[] = "/tmp/lxbig.elf";
static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxbig: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

/* The big program: exit with the word at BASE + WORD. Copied to the end of its file, so it names no other address. */
extern const char tiny_start[], tiny_end[];
#if defined(__x86_64__)
__asm__(".pushsection .rodata\ntiny_start:\n movl 0x41000000, %edi\n movl $231, %eax\n syscall\ntiny_end:\n.popsection\n");
#else
__asm__(".pushsection .rodata\ntiny_start:\n movz x1, #0x4100, lsl #16\n ldr w0, [x1]\n mov x8, #94\n svc #0\ntiny_end:\n"
        ".popsection\n");
#endif

struct elf_head {
    unsigned char ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
};
_Static_assert(sizeof(struct elf_head) == 120, "an ELF header and one program header");

static int make(long size, uint64_t filesz)
{
    static const struct elf_head h0 = {
        .ident = { 0x7f, 'E', 'L', 'F', 2, 1, 1 }, .type = 2, .machine = MACHINE, .version = 1,
        .entry = BASE + CODE, .phoff = 64, .ehsize = 64, .phentsize = 56, .phnum = 1,
        .p_type = 1, .p_flags = 5, .p_vaddr = BASE, .p_paddr = BASE, .p_align = 4096,
    };
    static struct elf_head h;
    static const uint32_t word = 42;
    int f = (int)sc4(LX_openat, -100, big, 01 | 0100 | 01000, 0755);
    h = h0;
    h.p_filesz = h.p_memsz = filesz;
    if (f < 0 || sc2(NR_ftruncate, f, size) != 0 || sc4(NR_pwrite64, f, &h, sizeof(h), 0) != (long)sizeof(h) ||
        sc4(NR_pwrite64, f, &word, 4, WORD) != 4 ||
        (size > CODE &&
         sc4(NR_pwrite64, f, tiny_start, tiny_end - tiny_start, CODE) != tiny_end - tiny_start))
        return 0;
    return sc1(LX_close, f) == 0;
}

/* Run it: its wait status, 100 for a program refused. */
static int run(void)
{
    static const char *argv[] = { big, 0 }, *envp[] = { 0 };
    int st = -1;
    long pid = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (pid == 0) {
        long rc = sc3(NR_execve, big, argv, envp);
        sc1(LX_exit_group, rc < 0 ? 100 : 101);
    }
    if (pid < 0 || sc4(LX_wait4, pid, &st, 0, 0) != pid)
        return -1;
    return st;
}

static void program(void)
{
    CHECK(make(SIZE, SIZE));
    CHECK(run() == 42 << 8);
    CHECK(make(20 * MIB, SIZE));                      /* the code past the file's end: a fault, never a run */
    CHECK(run() != 42 << 8);
    CHECK(sc3(LX_unlinkat, -100, big, 0) == 0);
}

static void space(void)
{
    long size = 8l << 30;
    char *p = (char *)sc6(LX_mmap, 0, size, 3, 0x4022, -1, 0);        /* PRIVATE | ANONYMOUS | NORESERVE */
    CHECK((long)p > 0);
    if ((long)p > 0) {
        p[0] = 1;
        p[size - 1] = 2;
        CHECK(p[0] == 1 && p[size - 1] == 2 && p[size / 2] == 0);
        CHECK(sc2(LX_munmap, p, size) == 0);
    }
}

static void files(void)
{
    enum { MANY = 3000 };
    struct { uint64_t cur, max; } was, now;
    int pair[2];
    CHECK(sc2(LX_getrlimit, 7, &was) == 0);
    now.cur = MANY + 8;
    now.max = was.max;
    if (was.max < now.cur)                            /* a machine with less memory holds fewer */
        return;
    CHECK(sc2(LX_setrlimit, 7, &now) == 0);
    CHECK(sc2(LX_pipe2, pair, 0) == 0);
    int last = pair[1], good = 1;
    while (last < MANY && good) {
        long n = sc1(LX_dup, pair[1]);
        good = n == last + 1;
        last = (int)n;
    }
    CHECK(good && last == MANY);
    CHECK(sc3(LX_write, last, "x", 1) == 1);
    CHECK(sc3(LX_dup3, pair[0], MANY + 1, 0) == MANY + 1);

    struct { int fd; short events, revents; } p = { MANY + 1, 1, 0 };
    long zero[2] = { 0, 0 };
    CHECK(sc5(LX_ppoll, &p, 1, zero, 0, 8) == 1 && p.revents == 1);
    char c = 0;
    CHECK(sc3(LX_read, MANY + 1, &c, 1) == 1 && c == 'x');
    CHECK(sc1(LX_close, 1000) == 0);
    CHECK(sc1(LX_dup, 0) == 1000);                    /* the lowest free one, as always */
    for (int fd = pair[0]; fd <= MANY + 1; fd++)
        sc1(LX_close, fd);
    CHECK(sc2(LX_setrlimit, 7, &was) == 0);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxbig", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("program", program);
    part("space", space);
    part("files", files);
    lx_puts(g_failed ? "lxbig: FAIL\n" : "lxbig: ok\n");
    return g_failed;
}
