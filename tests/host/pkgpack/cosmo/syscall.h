/* The system calls userland/system/pkgpack.cee makes, as functions of tests/host/pkgpack_host.c. */
#ifndef TEST_PKGPACK_SYSCALL_H
#define TEST_PKGPACK_SYSCALL_H

#include <uapi/cosmo/syscall.h>

long cosmo_open(const char *path, int flags, unsigned mode);
long cosmo_read(int h, void *buf, size_t len);
long cosmo_write(int h, const void *buf, size_t len);
long cosmo_close(int h);
long cosmo_lstat(const char *path, struct cosmo_stat *st);
long cosmo_unlink(const char *path);
long cosmo_rename(const char *from, const char *to);
long cosmo_getrandom(void *buf, size_t len);

#endif
