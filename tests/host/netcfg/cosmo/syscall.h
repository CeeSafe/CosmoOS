/* The system calls userland/system/netcfg.cee makes, as functions of tests/host/test_netcfg.c. */
#ifndef TEST_NETCFG_SYSCALL_H
#define TEST_NETCFG_SYSCALL_H

#include <uapi/cosmo/syscall.h>

long cosmo_open(const char *path, int flags, unsigned mode);
long cosmo_read(int h, void *buf, size_t len);
long cosmo_write(int h, const void *buf, size_t len);
long cosmo_close(int h);
long cosmo_unlink(const char *path);
long cosmo_rename(const char *from, const char *to);
long cosmo_sethostname(const char *name, size_t len);
long cosmo_sleep_ns(uint64_t ns);
long cosmo_syscall6(long nr, long a1, long a2, long a3, long a4, long a5, long a6);

#endif
