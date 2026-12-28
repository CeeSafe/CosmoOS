/* userland/system/pkgpack.cee as a program of the build host, for
 * tests/host/test_pkgpack.py: CosmoOS's system calls over POSIX's. */
#include <cosmo/syscall.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

int cosmo_program_main(int argc, char **argv);

static long answer(long rc)
{
    return rc < 0 ? -(long)errno : rc;
}

long cosmo_open(const char *path, int flags, unsigned mode)
{
    static const struct { int ours, theirs; } bits[] = {
        { COSMO_O_WRONLY, O_WRONLY }, { COSMO_O_CREAT, O_CREAT }, { COSMO_O_EXCL, O_EXCL }, { COSMO_O_NOFOLLOW, O_NOFOLLOW },
    };
    int to = 0;
    for (size_t i = 0; i < sizeof(bits) / sizeof(bits[0]); i++) {
        if (flags & bits[i].ours) {
            to |= bits[i].theirs;
            flags &= ~bits[i].ours;
        }
    }
    if (flags != 0) {
        fprintf(stderr, "pkgpack_host: open flags %#x\n", (unsigned)flags);
        abort();
    }
    return answer(open(path, to, mode));
}

long cosmo_read(int h, void *buf, size_t len)
{
    return answer(read(h, buf, len < 1000 ? len : 1000));   /* in parts, as a read may answer */
}

long cosmo_write(int h, const void *buf, size_t len)
{
    return answer(write(h, buf, len < 777 ? len : 777));
}

long cosmo_close(int h)
{
    return answer(close(h));
}

long cosmo_lstat(const char *path, struct cosmo_stat *st)
{
    struct stat s;
    if (lstat(path, &s) < 0)
        return -(long)errno;
    st->type = S_ISREG(s.st_mode) ? COSMO_DT_REG : S_ISDIR(s.st_mode) ? COSMO_DT_DIR : COSMO_DT_LNK;
    st->size = (uint64_t)s.st_size;
    return 0;
}

long cosmo_unlink(const char *path)
{
    return answer(unlink(path));
}

long cosmo_rename(const char *from, const char *to)
{
    return answer(rename(from, to));
}

long cosmo_getrandom(void *buf, size_t len)
{
    int h = open("/dev/urandom", O_RDONLY);
    long n = answer(read(h, buf, len));
    close(h);
    return n;
}

int main(int argc, char **argv)
{
    return cosmo_program_main(argc, argv);
}
