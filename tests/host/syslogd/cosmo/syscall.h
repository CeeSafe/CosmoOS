/* The system calls userland/system/syslogd.cee makes, as functions of tests/host/test_syslogd.c. */
#ifndef TEST_SYSLOGD_SYSCALL_H
#define TEST_SYSLOGD_SYSCALL_H

#include <uapi/cosmo/syscall.h>

long cosmo_socket(int family, int type, int proto);
long cosmo_bind_len(int h, const void *sa, size_t len);
long cosmo_connect_len(int h, const void *sa, size_t len);
long cosmo_sendto_len(int h, const void *buf, size_t len, const void *to, size_t tolen);
long cosmo_read(int h, void *buf, size_t len);
long cosmo_open(const char *path, int flags, unsigned mode);
long cosmo_write(int h, const void *buf, size_t len);
long cosmo_close(int h);
long cosmo_stat(const char *path, struct cosmo_stat *st);
long cosmo_lstat(const char *path, struct cosmo_stat *st);
long cosmo_unlink(const char *path);
long cosmo_rename(const char *from, const char *to);
long cosmo_chmod(const char *path, unsigned mode);
long cosmo_mkdir(const char *path, unsigned mode);
long cosmo_log(const char *s, size_t len);
long cosmo_klog(char *buf, size_t len);
long cosmo_sleep_ns(uint64_t ns);
uint64_t cosmo_clock_realtime_ns(void);

#endif
