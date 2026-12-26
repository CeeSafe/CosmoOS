/*
 * version.h - Kernel identity strings.
 *
 * COSMO_BUILD_ID and COSMO_BUILD_TYPE are injected by the build system
 * (build/toolchain.mk) from the git tree and BUILD variable, so a binary
 * always says which sources produced it.
 */

#ifndef KERNEL_VERSION_H
#define KERNEL_VERSION_H

#define KERNEL_NAME    "CosmoOS"
#define KERNEL_VERSION "0.0.1"
/* COSMO_SECURITY_VERSION, in the kernel's note (entry.S). */
extern const unsigned g_security_version;
/* The release the Linux personality reports: uname's `release` and the
 * first word after "Linux version" in /proc/version (S3). */
#define KERNEL_LINUX_RELEASE "6.0.0-cosmo"

#ifndef COSMO_BUILD_ID
#define COSMO_BUILD_ID "unknown"
#endif

/* The compiler /proc/version names (procfs.cee). A host test names its own. */
#ifndef PROCFS_COMPILER
#define PROCFS_COMPILER "clang " __clang_version__
#endif

#ifndef COSMO_BUILD_TYPE
#define COSMO_BUILD_TYPE "unknown"
#endif

#endif /* KERNEL_VERSION_H */
