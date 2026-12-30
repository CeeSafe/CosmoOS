# Host-side unit tests: kernel algorithms compiled natively with ASan and
# UBSan. The shim directory supplies host versions of the arch headers;
# everything else is the real kernel source.

HOST_CC ?= $(CC)
HOST_OUT := $(OUT)/host

# The generated C's rt.h includes <immintrin.h> on x86-64, which in a hosted
# program brings <stdlib.h> and with it libc's pid_t, by <mm_malloc.h>: the
# kernel's process.h has its own. No test takes memory by that header, and
# its guard keeps it out.
HOST_CFLAGS := -D__MM_MALLOC_H \
	-std=c11 -g -O1 -fno-omit-frame-pointer \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-Wall -Wextra -Werror -Wshadow -Wno-unused-function \
	-DCONFIG_DEBUG=1 -DCONFIG_SELFTEST=0 -DCONFIG_CRASH_TEST=0 -DCONFIG_FAULTINJECT=0 -DCONFIG_PERCPU_WARN=0 -DCONFIG_SCHED_CHAOS=0 \
	-I$(ROOT)/tests/host/shim \
	-I$(ROOT)/tests/host \
	$(CEE_CFLAGS) \
	-I$(ROOT)/kernel/include \
	-I$(ROOT)/kernel/memory \
	-I$(ROOT)/boot/protocol

HOST_LDFLAGS := -fsanitize=address,undefined

HOST_COMMON_SRCS := \
	tests/host/harness.c tests/host/weak.c \
	tests/host/shim_spinlock.c \
	kernel/memory/buddy.c

HOST_BUDDY_SRCS := $(HOST_COMMON_SRCS) tests/host/test_buddy.c
HOST_SLAB_SRCS  := $(HOST_COMMON_SRCS) kernel/memory/slab.c kernel/memory/kmalloc.c tests/host/test_slab.c
HOST_CRYPTO_SRCS := $(HOST_COMMON_SRCS) kernel/security/sha512.c kernel/security/ed25519.c kernel/security/blake2b.c \
	kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_crypto.c
HOST_WPA_CRYPTO_SRCS := $(HOST_COMMON_SRCS) kernel/security/sha1.c kernel/security/aes.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_wpa_crypto.c
HOST_RELSIG_SRCS := $(HOST_COMMON_SRCS) kernel/security/sha512.c kernel/security/ed25519.c userland/system/relsig.c tests/host/test_relsig.c
HOST_MODELF_SRCS := $(HOST_COMMON_SRCS) kernel/module/modelf.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_modelf.c
HOST_COSMOFS_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cosmofs.c
HOST_NETIF_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/netif.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_netif.c
HOST_NETDEV_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/netdev.c kernel-services/network/netns.c kernel-services/network/netif.c \
	kernel-services/network/loopback.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c kernel-services/network/cksum.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_netdev.c
HOST_NETPORT_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/netport.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_netport.c
HOST_WLAN_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/wlan.c kernel-services/network/wlanparse.c \
	kernel/security/sha1.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_wlan.c
HOST_WLANSTA_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/wlan.c kernel-services/network/wlanparse.c \
	kernel-services/network/wlansta.c kernel-services/network/wpa.c kernel/security/sha1.c kernel/security/aes.c \
	kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_wlansta.c
# WPA2's handshake and CCMP, with the hashes and the cipher they are made of.
HOST_WPA_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/wpa.c kernel/security/sha1.c kernel/security/aes.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_wpa.c
HOST_MBUF_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/mbuf.c kernel-services/network/netinfo.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_mbuf.c
HOST_LOOPBACK_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/loopback.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_loopback.c
HOST_ETHER_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/ether.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_ether.c
HOST_ARP_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/arp.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_arp.c
HOST_ND_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/nd.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_nd.c
HOST_DISKID_SRCS := $(HOST_COMMON_SRCS) drivers/storage/diskid.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_diskid.c
HOST_IPV6_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/ipv6.c kernel-services/network/icmp6.c \
	kernel-services/network/ipfrag.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_ipv6.c
HOST_ADDR6_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/addr6.c kernel-services/network/ipv6.c \
	kernel-services/network/icmp6.c kernel-services/network/nd.c kernel-services/network/ipfrag.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_addr6.c
HOST_IPV4_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/ipv4.c kernel-services/network/ipfrag.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_ipv4.c
HOST_UDP_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/udp.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel-services/network/inet.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_udp.c
HOST_SYSFS_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/sysfs/sysfs.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_sysfs.c
HOST_NETLINK_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/netlink.c kernel-services/network/rtnetlink.c \
	kernel-services/network/mbuf.c kernel-services/network/netinfo.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_netlink.c
HOST_RAW_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/raw.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/inet.c kernel-services/network/cksum.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_raw.c
HOST_FW_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/fw.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_fw.c
HOST_NAT_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/nat.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel-services/network/cksum.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_nat.c
HOST_SOCKET_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/inet.c kernel-services/network/socket.c kernel-services/network/socket_floor.c \
	kernel-services/network/mbuf.c kernel-services/network/netinfo.c kernel/process/cred.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_socket.c
# TCP over the TCP fuzz target's host (tests/fuzz/shim_net.c) and the rest of the stack as the kernel's.
HOST_TCP_SRCS := $(HOST_COMMON_SRCS) tests/fuzz/shim_net.c kernel-services/network/ether.c kernel-services/network/arp.c \
	kernel-services/network/nd.c kernel-services/network/ipv4.c kernel-services/network/ipfrag.c kernel-services/network/ipv6.c \
	kernel-services/network/icmp6.c kernel-services/network/addr6.c \
	kernel-services/network/udp.c kernel-services/network/raw.c kernel-services/network/tcp.c kernel-services/network/tcp_ring.c \
	kernel-services/network/tcp_ranges.c \
	kernel-services/network/tcp_floor.c kernel-services/network/nat.c kernel-services/network/fw.c \
	kernel-services/network/mbuf.c kernel-services/network/netinfo.c kernel-services/network/cksum.c kernel-services/network/inet.c \
	kernel-services/network/dhcp.c kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_tcp.c
# TCP's two ends over a link of the test's: the same host.
HOST_TCP_LINK_SRCS := $(filter-out tests/host/test_tcp.c,$(HOST_TCP_SRCS)) tests/host/test_tcp_link.c
# The DHCP client over the same host as TCP's.
HOST_DHCP_SRCS := $(filter-out tests/host/test_tcp.c,$(HOST_TCP_SRCS)) tests/host/test_dhcp.c
# The tap's DHCP server and DNS proxy over the same host, its tap, sockets and threads the test's.
HOST_TAPSVC_SRCS := $(filter-out tests/host/test_dhcp.c,$(HOST_DHCP_SRCS)) kernel-services/network/tapsvc.c \
	tests/host/test_tapsvc.c
# The tap and its devices alone, over real mbufs: everything else is the test's.
HOST_TAP_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/tap.c kernel-services/network/mbuf.c kernel-services/network/netinfo.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_tap.c
# /proc/net's renderer alone: the listings and the allocator are the test's.
HOST_PROCNET_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/procnet.c kernel-services/network/procnet_floor.c kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_procnet.c
HOST_MEMDEV_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/memdev.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_memdev.c
HOST_MOUNTNS_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/mountns.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_mountns.c
HOST_BLKCTL_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/blkctl.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_blkctl.c
HOST_DISKNODES_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/disknodes.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_disknodes.c
HOST_PROGRAMS_SRCS := $(HOST_COMMON_SRCS) kernel/security/programs.c kernel/security/sha512.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_programs.c
HOST_LOOPDEV_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/loopdev.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_loopdev.c
HOST_PAGECACHE_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/pagecache.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_pagecache.c
HOST_RAMFS_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/ramfs.c \
	kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_ramfs.c
HOST_FSCTL_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/fsctl.c \
	kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_fsctl.c
# The VFS core over a filesystem of the test's own: mount namespaces are the kernel's, the page cache, objects,
# credentials, processes, devices and waits the test's.
HOST_VFS_SRCS := $(HOST_COMMON_SRCS) kernel-services/vfs/vfs_dir.c kernel-services/vfs/vfs_vnode.c kernel-services/vfs/vfs_mount.c \
	kernel-services/vfs/vfs_walk.c kernel-services/vfs/vfs_file.c kernel-services/vfs/mountns.c kernel-services/vfs/bind.c kernel-services/vfs/overlay.c \
	kernel/process/cred.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_vfs.c
# Overlays, over the VFS and ramfs themselves, held against a plain tree.
HOST_OVERLAY_SRCS := $(filter-out tests/host/test_vfs.c,$(HOST_VFS_SRCS)) kernel-services/vfs/ramfs.c \
	tests/host/test_overlay.c
HOST_SPAWN_REQUEST_SRCS := $(HOST_COMMON_SRCS) kernel/syscall/procs.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_spawn_request.c
# /proc: the process table, terminals, handles, scheduler, clocks, memory figures, mounts, the network stack's
# tables and the vnode cache are the test's.
HOST_PROCFS_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/procfs/procfs.c \
	kernel-services/filesystem/procfs/procmore.c \
	kernel/core/printf.c kernel/process/cred.c kernel/process/spec_control.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_procfs.c
HOST_INET_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/inet.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_inet.c
HOST_CKSUM_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/cksum.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cksum.c
HOST_LZ4_SRCS := $(HOST_COMMON_SRCS) kernel/core/lz4.c kernel/core/lz4_decode.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_lz4.c
HOST_CHACHA_SRCS := $(HOST_COMMON_SRCS) kernel/security/chacha20.c tests/host/test_chacha20.c
HOST_KEYSLOT_SRCS := $(HOST_COMMON_SRCS) kernel/security/chacha20.c kernel/security/blake2b.c userland/lib/argon2.c \
	userland/lib/keyslot.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_keyslot.c
HOST_LIBC_SRCS := tests/host/test_libc.c
# The C library's float code, under names of its own (tests/host/math/names.h): beside the host's, a rename at a time.
HOST_FLOAT_SRCS := libc/src/fpconv.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c
HOST_MATH_SRCS := libc/src/math.c $(HOST_FLOAT_SRCS) tests/host/test_math.c
HOST_FLOAT_FLAGS := -ffp-contract=off -fno-builtin -fno-math-errno
HOST_PKG_SRCS := tests/host/test_pkg.c pkg/manifest.c pkg/pkgparse.c pkg/tar.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c
HOST_LINUX_SRCS := tests/host/test_linux.c compat/linux/lxconv.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c
HOST_HV_SRCS := $(HOST_COMMON_SRCS) kernel/arch/x86_64/nested.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_hv.c
HOST_FDT_SRCS := $(HOST_COMMON_SRCS) tools/fdt/fdt.c tools/fdt/fdt_read.c tests/host/test_fdt.c
HOST_VBLK_SRCS := $(HOST_COMMON_SRCS) userland/system/vq.c userland/system/vblk.c tests/host/test_vblk_dev.c
HOST_VNET_SRCS := $(HOST_COMMON_SRCS) userland/system/vq.c userland/system/vnet.c tests/host/test_vnet_dev.c
HOST_VMX_SRCS := $(HOST_COMMON_SRCS) kernel/arch/x86_64/nested.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_vmx.c
HOST_HV_S2_SRCS := $(HOST_COMMON_SRCS) kernel/arch/aarch64/hv_s2.c tests/host/test_hv_s2.c
HOST_RELOC_A64_SRCS := $(HOST_COMMON_SRCS) kernel/arch/aarch64/modreloc.c tests/host/test_reloc_aarch64.c
HOST_RELOC_X64_SRCS := $(HOST_COMMON_SRCS) kernel/arch/x86_64/modreloc.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_reloc_x86_64.c
HOST_VIRTQ_SRCS := $(HOST_COMMON_SRCS) drivers/virtio/virtqueue.c drivers/virtio/virtq_used.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_virtq.c
HOST_MBR_SRCS := $(HOST_COMMON_SRCS) kernel/block/mbr.c kernel/block/gpt.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_mbr.c
# FAT volumes made by mtools, as the boot disk is.
HOST_FAT_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/fat/fat.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_fat.c
# ext volumes, which e2fsprogs made once (ext_images.py).
HOST_EXT_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/ext/ext.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_ext.c
# ISO 9660 volumes, which xorriso and genisoimage made once (iso_images.py).
HOST_ISO_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/iso/iso.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_iso.c
HOST_SECCOMP_SRCS := $(HOST_COMMON_SRCS) kernel/syscall/seccomp.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_seccomp.c
HOST_AUDIT_SRCS := $(HOST_COMMON_SRCS) kernel/process/audit.c kernel/process/cred.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_audit.c
HOST_CRED_SRCS := $(HOST_COMMON_SRCS) kernel/process/cred.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cred.c
HOST_QUIESCE_SRCS := $(HOST_COMMON_SRCS) tests/host/test_quiesce.c
HOST_SYNC_SRCS := $(HOST_COMMON_SRCS) kernel/scheduler/wait.c kernel/scheduler/wait_floor.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c kernel/scheduler/completion.c kernel/scheduler/completion_floor.c kernel/scheduler/semaphore.c \
	kernel/scheduler/mutex.c kernel/scheduler/mutex_floor.c tests/host/sync_baton.c tests/host/sync_sched.c tests/host/test_sync.c
HOST_LOCKDEP_SRCS := $(HOST_COMMON_SRCS) tests/host/test_lockdep.c
HOST_LOCKUP_SRCS := $(HOST_COMMON_SRCS) tests/host/test_lockup.c
HOST_FBVALID_SRCS := $(HOST_COMMON_SRCS) kernel/core/fbvalid.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_fbvalid.c
HOST_DISPLAY_SRCS := $(HOST_COMMON_SRCS) boot/uefi/display_pick.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_display.c
# Partitions alone: the block layer, the GPT parser, the threads and the allocator are the test's.
HOST_PART_SRCS := $(HOST_COMMON_SRCS) kernel/block/part.c kernel/block/mbr.c kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_part.c
# The RAM block device alone: the block layer, the threads and the allocator are the test's.
HOST_RAMBLK_SRCS := $(HOST_COMMON_SRCS) kernel/block/ramblk.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_ramblk.c
# The block layer alone: the drivers, the threads, the clock, the partitions and the allocator are the test's.
HOST_BLK_SRCS := $(HOST_COMMON_SRCS) kernel/block/blk.c kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_blk.c
# The storage pool alone: the block layer's synchronous I/O, the references and the allocator are the test's.
HOST_POOL_SRCS := $(HOST_COMMON_SRCS) kernel-services/storage/pool.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_pool.c
HOST_GPT_SRCS := $(HOST_COMMON_SRCS) kernel/block/gpt.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c kernel/core/cmdline.c tests/host/test_gpt.c
HOST_CPUTIME_SRCS := $(HOST_COMMON_SRCS) kernel/process/cputime.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cputime.c
HOST_NICE_SRCS := $(HOST_COMMON_SRCS) kernel/process/nice.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_nice.c
HOST_DOMAIN_SRCS := $(HOST_COMMON_SRCS) kernel/process/domain.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_domain.c
HOST_CGROUP_SRCS := $(HOST_COMMON_SRCS) kernel/process/cgroup.c kernel/scheduler/fair.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cgroup.c
HOST_DEVFILTER_SRCS := $(HOST_COMMON_SRCS) kernel/process/devfilter.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_devfilter.c
HOST_FAIR_SRCS := $(HOST_COMMON_SRCS) kernel/scheduler/fair.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_fair.c
HOST_UPBE_SRCS := $(HOST_COMMON_SRCS) userland/system/upgrade_be.c tests/host/test_upgrade_be.c
# Roadmap 1.3 R2: cosmo-seed's readers, generated from seed.cee, alone (no harness: test_seed.py also runs it as a tool).
HOST_SEED_SRCS := userland/system/seed.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_seed.c
HOST_METADATA_SRCS := $(HOST_COMMON_SRCS) userland/system/metadata.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_metadata.c
# cosmo-upgrade's CeeSafe parts, generated from upgrade_parts.cee, alone.
HOST_NTFS_SHRINK_SRCS := userland/system/ntfs_shrink.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_ntfs_shrink.c
HOST_LOAD_OPTION_SRCS := boot/uefi/load_option.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_load_option.c
HOST_FLOOR_SRCS := boot/uefi/floor.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_floor.c
HOST_START_PROGRAMS_SRCS := boot/uefi/programs.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_start_programs.c
HOST_KERNEL_ELF_SRCS := boot/uefi/elf.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_kernel_elf.c
HOST_INSTALL_TABLE_SRCS := userland/system/install_table.c kernel/block/gpt.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_install_table.c
HOST_UPGRADE_PARTS_SRCS := userland/system/upgrade_parts.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_upgrade_parts.c
HOST_NETPARSE_SRCS := $(HOST_COMMON_SRCS) kernel-services/network/netparse.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_netparse.c
HOST_ELF_SRCS := $(HOST_COMMON_SRCS) kernel/process/elfparse.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_elf.c
HOST_SYSLOGD_SRCS := $(HOST_COMMON_SRCS) userland/system/syslogd.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_syslogd.c
# What `pkg build` packs with, as a program of this host: test_pkgpack.py runs it.
HOST_PKGPACK_SRCS := userland/system/pkgpack.c userland/system/ed25519sign.c kernel/security/sha512.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/pkgpack_host.c
HOST_WALLCLOCK_SRCS := $(HOST_COMMON_SRCS) kernel/timer/wallclock.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_wallclock.c
HOST_SPEC_SRCS := $(HOST_COMMON_SRCS) kernel/arch/x86_64/spec.c kernel/process/spec_control.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_spec.c
# Memory by turns: the page tables are the test's.
HOST_TURN_SRCS := $(HOST_COMMON_SRCS) kernel/memory/turn.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_turn.c
# Swap: the page tables, the disks and the programs are the test's.
HOST_SWAP_SRCS := $(HOST_COMMON_SRCS) kernel/memory/swap.c kernel/security/chacha20.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_swap.c
HOST_SMBIOS_SRCS := $(HOST_COMMON_SRCS) drivers/acpi/smbios.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_smbios.c
# The TPM's driver whole: its registers are a simulated chip's.
HOST_TPM_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_tpm.c
HOST_ACPI_SRCS := $(HOST_COMMON_SRCS) drivers/acpi/acpi_parse.c drivers/acpi/acpi_sleep.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_acpi.c
HOST_AML_SRCS := $(HOST_COMMON_SRCS) drivers/acpi/aml.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_aml.c
HOST_ACPIDEV_SRCS := $(HOST_COMMON_SRCS) drivers/acpi/aml.c drivers/acpi/acpi_ns.c drivers/acpi/acpi_bus.c drivers/acpi/acpi_crs.c \
	drivers/acpi/acpi_events.c drivers/acpi/acpi_clock.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_acpi_devices.c
# The RTL8168 driver whole, against a simulated device: the test's registers, PCI bus, DMA, threads and interfaces.
HOST_RTL8168_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_rtl8168.c
# VMware's adapter's driver, the same way.
HOST_VMXNET3_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_vmxnet3.c
# And the RTL8125 driver.
HOST_RTL8125_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_rtl8125.c
# And Amazon's adapter's.
HOST_ENA_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_ena.c
# And Google's.
HOST_GVE_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_gve.c
# And Intel's Wi-Fi chip's, with the firmware that runs on it.
HOST_IWM_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_iwm.c
# And the virtio SCSI host's, whose virtio core and block layer are the test's.
HOST_VIRTIO_SCSI_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_virtio_scsi.c

HOST_IGB_SRCS := $(HOST_COMMON_SRCS) kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_igb.c
# Sound: /dev/dsp and the Intel HD Audio driver, whole; the controller, its codecs and the program are the test's.
HOST_SOUND_SRCS := $(HOST_COMMON_SRCS) kernel-services/audio/dsp.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_sound.c
# ALSA's interface over it, with a card that is the test's.
HOST_ALSA_SRCS := $(HOST_COMMON_SRCS) kernel-services/audio/dsp.c kernel-services/audio/alsa.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_alsa.c
# VMBus, its disks and its network adapters: the kernel's services and the whole of Hyper-V are the test's.
HOST_VMBUS_SRCS := $(HOST_COMMON_SRCS) drivers/vmbus/vmbus.c drivers/vmbus/netvsc.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_vmbus.c
# USB speakers' driver whole, with the decoder of descriptors and what the controller is told of an endpoint: the USB core,
# the device and /dev/dsp are the test's.
HOST_USB_AUDIO_SRCS := $(HOST_COMMON_SRCS) drivers/usb/xhci_ep.c drivers/usb/usb_desc.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_usb_audio.c
# USB network adapters' driver whole, with the core's reading of a configuration: the USB core and the adapter are the test's.
HOST_USB_ETHER_SRCS := $(HOST_COMMON_SRCS) drivers/usb/usb_config.c drivers/usb/usb_desc.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_usb_ether.c
# The screen and the input for one program; the console, a display driver and the program are the test's.
HOST_SCREEN_SRCS := $(HOST_COMMON_SRCS) kernel-services/input/display.c kernel-services/input/input.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_screen.c
# The console as a terminal: the framebuffer's screen and the keyboards' keys; the pixels, the timer and the tty are the test's.
HOST_CONTERM_SRCS := $(HOST_COMMON_SRCS) kernel/core/fbscreen.c kernel/core/font8x16.c kernel/tty/contty.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_conterm.c
HOST_USB_HID_SRCS := $(HOST_COMMON_SRCS) drivers/usb/usb_desc.c kernel/tty/contty.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_usb_hid.c
HOST_USBDESC_SRCS := $(HOST_COMMON_SRCS) drivers/usb/usb_desc.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_usbdesc.c
# cosmofs's tree walk alone: the buffers, the address map and the allocator are the test's.
HOST_CFSREACH_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_reach.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsreach.c
# cosmofs's clones alone: the snapshot list, the trees, the transaction and the allocator are the test's.
HOST_CFSCLONE_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_clone.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsclone.c
# cosmofs's rollback alone, with the record's real checks: the list, the trees, the inodes, the blocks and the transaction are the test's.
HOST_CFSROLLBACK_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_rollback.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsrollback.c
# cosmofs's scrub alone: the blocks and their copies, the lists, the trees, the lock and the clock are the test's.
HOST_CFSSCRUB_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_scrub.c \
	kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsscrub.c tests/host/cfs_mapshape.c
# cosmofs's keys with the real ciphers and hashes: the pool, the buffers, the transaction and the random source are the test's.
HOST_CFSCRYPT_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_crypt.c \
	kernel/security/chacha20.c \
	kernel/security/sha512.c kernel/security/blake2b.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_cfscrypt.c
# cosmofs's resilver and pool commands: the pool's operations, the labels, the holds and the devices are the test's.
HOST_CFSRESILVER_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_resilver.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfsresilver.c
# cosmofs's members with the real label and table checks: the devices, the pool, the buffers and the allocator are the test's.
HOST_CFSMEMBER_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_member.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/core/printf.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsmember.c
# cosmofs's structural check with the real entry decoders: the blocks, the trees, the lists, the mount and the device are the test's.
HOST_CFSCHECK_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_check.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfscheck.c tests/host/cfs_mapshape.c
# cosmofs's snapshots with the real list decoders: the blocks, the buffers, the allocator, the transaction and the clones are the test's.
HOST_CFSSNAP_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_snap.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfssnap.c
# cosmofs's checksums, headers and buffer cache with the real BLAKE2b, CRC32C and decoders: the pool, the repair, the key table and the allocator are the test's.
HOST_CFSBUF_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_buf.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/security/blake2b.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfsbuf.c
# cosmofs's allocation and inode map with the real address and slot checks: the buffers, the clone and the transaction are the test's.
HOST_CFSALLOC_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_alloc.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsalloc.c
# cosmofs's commit with the real buffer cache, allocator, inode map and decoders: the disk, the pool and every other hook are the test's.
HOST_CFSCOMMIT_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_commit.c \
	kernel-services/filesystem/cosmofs/cosmofs_buf.c \
	kernel-services/filesystem/cosmofs/cosmofs_alloc.c kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c \
	kernel/security/blake2b.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfscommit.c
# cosmofs's format with the real slot check and CRC32C: the devices, the pool, the seals and the key and label writers are the test's.
HOST_CFSFORMAT_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_format.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsformat.c
# cosmofs's corruption hook with the real DVA mapping and entry and list decoders: the inodes, directories, buffers and allocators are the test's.
HOST_CFSCORRUPT_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_corrupt.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfscorrupt.c tests/host/cfs_mapshape.c
# cosmofs's stats, key operations and test hooks: the filesystem and everything it calls are the test's.
HOST_CFSHOOKS_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_hooks.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfshooks.c
# cosmofs's mount and unmount: the pool, the buffers, the members, the key table, the replays, threads and the VFS are the test's.
HOST_CFSCORE_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_core.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfscore.c
# cosmofs's snapshot fsctl: the snapshots, the walks, the rollback record and the lock are the test's.
HOST_CFSSNAPCTL_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_snapctl.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfssnapctl.c
# cosmofs's file checksums with the real CRC32C: the buffer cache, the copies, the cipher and the codec are the test's.
HOST_CFSCSUM_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_csum.c kernel/core/crc32c.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfscsum.c tests/host/cfs_mapshape.c
# a cosmofs file's blocks with the real DVA and run checks and CRC32C: the cache, allocator, entries, cipher and codec are the test's.
HOST_CFSDATA_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_data.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsdata.c
# a cosmofs file's map as a list and as a tree against a model, with the self-test seams that lower their bounds.
HOST_CFSMAP_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_data.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsmap.c
# a cosmofs regular file's vnode operations: the map, reads, writes, inode, locks and commit are the test's.
HOST_CFSFILE_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_file.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfsfile.c tests/host/cfs_mapshape.c
# cosmofs's vnodes: the cache, the inodes and the operation tables are the test's.
HOST_CFSVNODE_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_vnode.c \
	kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfsvnode.c
# cosmofs's directory blocks, .snapshots and tree locks with the real entry decoders: the rest is the test's.
HOST_CFSDIRBLK_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsdirblk.c
# cosmofs's directory operations with the real directory helpers and entry decoders: the rest is the test's.
HOST_CFSDIR_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cosmofs_dir.c \
	kernel-services/filesystem/cosmofs/cosmofs.c \
	kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_cfsdir.c
HOST_CFSPARSE_SRCS := $(HOST_COMMON_SRCS) kernel-services/filesystem/cosmofs/cfsparse.c kernel/core/crc32c.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_cfsparse.c
HOST_HANDLES_SRCS := $(HOST_COMMON_SRCS) kernel/object/object.c kernel/object/object_floor.c kernel/object/handle.c kernel/object/handle_floor.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c tests/host/test_handles.c
HOST_PCI_BAR_SRCS := $(HOST_COMMON_SRCS) tests/host/test_pci_bar.c
HOST_ENTROPY_SRCS := $(HOST_COMMON_SRCS) kernel/core/entropy_health.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_entropy.c
HOST_JITTER_SRCS := $(HOST_COMMON_SRCS) kernel/core/jitter.c kernel/ceesafe/ceesafe_rt_core.c tests/host/ceesafe_panic.c \
	tests/host/test_jitter.c

HOST_NETCFG_SRCS := $(HOST_COMMON_SRCS) userland/system/netcfg.c kernel/ceesafe/ceesafe_rt_core.c \
	tests/host/ceesafe_panic.c tests/host/test_netcfg.c
HOST_VMNET_SRCS := $(subst netcfg,vmnet,$(HOST_NETCFG_SRCS))
HOST_IP_SRCS := $(subst netcfg,ip,$(HOST_NETCFG_SRCS))
HOST_WIFI_SRCS := $(subst netcfg,wifi,$(HOST_NETCFG_SRCS))
HOST_NFT_SRCS := $(subst netcfg,nft,$(HOST_NETCFG_SRCS))
HOST_TESTS := $(HOST_OUT)/test_cksum $(HOST_OUT)/test_inet $(HOST_OUT)/test_ether $(HOST_OUT)/test_loopback $(HOST_OUT)/test_mbuf $(HOST_OUT)/test_netif $(HOST_OUT)/test_netdev $(HOST_OUT)/test_netport $(HOST_OUT)/test_wlan $(HOST_OUT)/test_wlansta $(HOST_OUT)/test_wpa $(HOST_OUT)/test_arp $(HOST_OUT)/test_nd $(HOST_OUT)/test_diskid $(HOST_OUT)/test_ipv6 $(HOST_OUT)/test_addr6 $(HOST_OUT)/test_ipv4 $(HOST_OUT)/test_udp $(HOST_OUT)/test_raw $(HOST_OUT)/test_netlink $(HOST_OUT)/test_fw $(HOST_OUT)/test_nat $(HOST_OUT)/test_socket $(HOST_OUT)/test_tcp $(HOST_OUT)/test_dhcp $(HOST_OUT)/test_tapsvc $(HOST_OUT)/test_tap $(HOST_OUT)/test_procnet $(HOST_OUT)/test_procfs $(HOST_OUT)/test_sysfs $(HOST_OUT)/test_memdev $(HOST_OUT)/test_mountns $(HOST_OUT)/test_blkctl $(HOST_OUT)/test_pagecache $(HOST_OUT)/test_ramfs $(HOST_OUT)/test_fsctl $(HOST_OUT)/test_vfs $(HOST_OUT)/test_overlay $(HOST_OUT)/test_interrupt $(HOST_OUT)/test_buddy $(HOST_OUT)/test_slab $(HOST_OUT)/test_crypto $(HOST_OUT)/test_wpa_crypto $(HOST_OUT)/test_relsig $(HOST_OUT)/test_modelf $(HOST_OUT)/test_cosmofs $(HOST_OUT)/test_libc $(HOST_OUT)/test_math $(HOST_OUT)/test_pkg $(HOST_OUT)/test_linux $(HOST_OUT)/test_hv $(HOST_OUT)/test_vmx $(HOST_OUT)/test_hv_s2 $(HOST_OUT)/test_reloc_aarch64 $(HOST_OUT)/test_reloc_x86_64 $(HOST_OUT)/test_virtq $(HOST_OUT)/test_cred $(HOST_OUT)/test_audit $(HOST_OUT)/test_seccomp $(HOST_OUT)/test_fat $(HOST_OUT)/test_ext $(HOST_OUT)/test_iso $(HOST_OUT)/test_mbr $(HOST_OUT)/test_quiesce $(HOST_OUT)/test_lockdep $(HOST_OUT)/test_lockdep_threads $(HOST_OUT)/test_lockup $(HOST_OUT)/test_lz4 $(HOST_OUT)/test_chacha20 $(HOST_OUT)/test_keyslot $(HOST_OUT)/test_fbvalid $(HOST_OUT)/test_display $(HOST_OUT)/test_load_option $(HOST_OUT)/test_kernel_elf $(HOST_OUT)/test_floor $(HOST_OUT)/test_start_programs $(HOST_OUT)/test_fdt $(HOST_OUT)/test_vblk_dev $(HOST_OUT)/test_vnet_dev $(HOST_OUT)/test_gpt $(HOST_OUT)/test_part $(HOST_OUT)/test_ramblk $(HOST_OUT)/test_blk $(HOST_OUT)/test_pool $(HOST_OUT)/test_cputime $(HOST_OUT)/test_nice $(HOST_OUT)/test_domain $(HOST_OUT)/test_cgroup $(HOST_OUT)/test_devfilter $(HOST_OUT)/test_fair $(HOST_OUT)/test_upgrade_be $(HOST_OUT)/test_seed $(HOST_OUT)/test_metadata $(HOST_OUT)/test_upgrade_parts $(HOST_OUT)/test_install_table $(HOST_OUT)/test_ntfs_shrink $(HOST_OUT)/test_pci_bar $(HOST_OUT)/test_jitter $(HOST_OUT)/test_entropy $(HOST_OUT)/test_handles $(HOST_OUT)/test_netparse $(HOST_OUT)/test_elf $(HOST_OUT)/test_cfsparse $(HOST_OUT)/test_cfsreach $(HOST_OUT)/test_cfsclone $(HOST_OUT)/test_cfsrollback $(HOST_OUT)/test_cfsscrub $(HOST_OUT)/test_cfscrypt $(HOST_OUT)/test_cfsresilver $(HOST_OUT)/test_cfsmember $(HOST_OUT)/test_cfscheck $(HOST_OUT)/test_cfssnap $(HOST_OUT)/test_cfsbuf $(HOST_OUT)/test_cfsalloc $(HOST_OUT)/test_cfscommit $(HOST_OUT)/test_cfsformat $(HOST_OUT)/test_cfscorrupt $(HOST_OUT)/test_cfshooks $(HOST_OUT)/test_cfscore $(HOST_OUT)/test_cfssnapctl $(HOST_OUT)/test_cfscsum $(HOST_OUT)/test_cfsdata $(HOST_OUT)/test_cfsfile $(HOST_OUT)/test_cfsvnode $(HOST_OUT)/test_cfsdirblk $(HOST_OUT)/test_cfsdir $(HOST_OUT)/test_usbdesc $(HOST_OUT)/test_rtl8168 $(HOST_OUT)/test_rtl8125 $(HOST_OUT)/test_vmxnet3 $(HOST_OUT)/test_igb $(HOST_OUT)/test_sound $(HOST_OUT)/test_alsa $(HOST_OUT)/test_ena $(HOST_OUT)/test_gve $(HOST_OUT)/test_iwm $(HOST_OUT)/test_virtio_scsi $(HOST_OUT)/test_usb_audio $(HOST_OUT)/test_usb_ether $(HOST_OUT)/test_usb_hid $(HOST_OUT)/test_conterm $(HOST_OUT)/test_screen $(HOST_OUT)/test_vmbus $(HOST_OUT)/test_aml $(HOST_OUT)/test_acpi_devices $(HOST_OUT)/test_acpi $(HOST_OUT)/test_smbios $(HOST_OUT)/test_tpm $(HOST_OUT)/test_spec $(HOST_OUT)/test_turn $(HOST_OUT)/test_swap $(HOST_OUT)/test_disknodes $(HOST_OUT)/test_loopdev $(HOST_OUT)/test_programs $(HOST_OUT)/test_wallclock $(HOST_OUT)/test_syslogd $(HOST_OUT)/test_tcp_link $(HOST_OUT)/test_netcfg $(HOST_OUT)/test_vmnet $(HOST_OUT)/test_ip $(HOST_OUT)/test_wifi $(HOST_OUT)/test_nft $(HOST_OUT)/test_spawn_request $(HOST_OUT)/test_cfsmap $(HOST_OUT)/test_sync

$(HOST_OUT)/test_fbvalid: $(call src_paths,$(HOST_FBVALID_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

# The loader's display mode decisions: boot/uefi, which the kernel's
# include path does not reach.
$(HOST_OUT)/test_display: $(call src_paths,$(HOST_DISPLAY_SRCS)) $(ROOT)/boot/uefi/display_pick.h $(ROOT)/boot/uefi/efi.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/boot/uefi $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_entropy: $(call src_paths,$(HOST_ENTROPY_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_ENTROPY_SRCS)) $(HOST_LDFLAGS) -lm -o $@

$(HOST_OUT)/test_jitter: $(call src_paths,$(HOST_JITTER_SRCS)) $(ROOT)/kernel/include/kernel/jitter.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DJITTER_HOST_TEST=1 $(call src_paths,$(HOST_JITTER_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_pci_bar: $(call src_paths,$(HOST_PCI_BAR_SRCS)) $(ROOT)/kernel/include/kernel/pci_bar.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_PCI_BAR_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_upgrade_be: $(call src_paths,$(HOST_UPBE_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_metadata: $(call src_paths,$(HOST_METADATA_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_seed: $(call src_paths,$(HOST_SEED_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_load_option: $(call src_paths,$(HOST_LOAD_OPTION_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_kernel_elf: $(call src_paths,$(HOST_KERNEL_ELF_SRCS)) $(ROOT)/tests/host/kernel_image.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/boot/uefi -I$(ROOT)/boot/protocol $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_start_programs: $(call src_paths,$(HOST_START_PROGRAMS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DEFI_OF_A_TEST -I$(ROOT)/boot/uefi -I$(ROOT)/boot/protocol $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_floor: $(call src_paths,$(HOST_FLOOR_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DEFI_OF_A_TEST -I$(ROOT)/boot/uefi -I$(ROOT)/boot/protocol $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_ntfs_shrink: $(call src_paths,$(HOST_NTFS_SHRINK_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_install_table: $(call src_paths,$(HOST_INSTALL_TABLE_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_upgrade_parts: $(call src_paths,$(HOST_UPGRADE_PARTS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_gpt: $(call src_paths,$(HOST_GPT_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_part: $(call src_paths,$(HOST_PART_SRCS)) $(ROOT)/kernel/include/kernel/part.h $(ROOT)/kernel/include/kernel/blk.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_ramblk: $(call src_paths,$(HOST_RAMBLK_SRCS)) $(ROOT)/kernel/include/kernel/ramblk.h $(ROOT)/kernel/include/kernel/blk.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# Built with fault injection on: the test is the hook (faultinject_should_fail) the layer's two injection points call.
$(HOST_OUT)/test_blk: $(call src_paths,$(HOST_BLK_SRCS)) $(ROOT)/kernel/include/kernel/blk.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -UCONFIG_FAULTINJECT -DCONFIG_FAULTINJECT=1 -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_pool: $(call src_paths,$(HOST_POOL_SRCS)) $(ROOT)/kernel/include/kernel/storage.h $(ROOT)/kernel/include/kernel/blk.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cputime: $(call src_paths,$(HOST_CPUTIME_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_nice: $(call src_paths,$(HOST_NICE_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_domain: $(call src_paths,$(HOST_DOMAIN_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cgroup: $(call src_paths,$(HOST_CGROUP_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_devfilter: $(call src_paths,$(HOST_DEVFILTER_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_fair: $(call src_paths,$(HOST_FAIR_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_buddy: $(call src_paths,$(HOST_BUDDY_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_slab: $(call src_paths,$(HOST_SLAB_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_crypto: $(call src_paths,$(HOST_CRYPTO_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_wpa_crypto: $(call src_paths,$(HOST_WPA_CRYPTO_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

# relsig.c reads the key ring with opendir: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_relsig: $(call src_paths,$(HOST_RELSIG_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_modelf: $(call src_paths,$(HOST_MODELF_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -DMODELF_HOST_TEST=1 $^ $(HOST_LDFLAGS) -o $@

#
# This test is one translation unit that `#include`s the library sources it
# exercises, so its prerequisites are whatever that file pulls in -- and
# they were written out by hand here, once per source, until the list fell
# one behind the file. `libc/src/tlsscan.c` was the fourth include and the
# third name, so editing it rebuilt nothing: `gmake host-test` re-ran the
# *previous* binary and reported ok, which made three regression tests pass
# against a bug that had been reintroduced on purpose to fail them.
#
# So the compiler writes the list instead. `-MMD` records every file the
# translation unit actually read, headers included, and the `-include`
# below feeds them back as prerequisites on the next run. A list nobody
# maintains cannot fall behind.
#
-include $(HOST_OUT)/test_libc.d

$(HOST_OUT)/test_libc: $(call src_paths,$(HOST_LIBC_SRCS) $(HOST_FLOAT_SRCS)) $(ROOT)/tests/host/math/names.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) -std=c11 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-Wall -Wextra -Werror -Wno-missing-prototypes -Wno-builtin-requires-header -Wno-incompatible-library-redeclaration \
		-MMD -MF $@.d -MT $@ \
		-DLIBC_HOST_TEST=1 -c $< -o $@.o
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(HOST_FLOAT_FLAGS) -include $(ROOT)/tests/host/math/names.h $@.o \
		$(call src_paths,$(HOST_FLOAT_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_math: $(call src_paths,$(HOST_MATH_SRCS)) $(ROOT)/tests/host/math/names.h $(ROOT)/tests/host/math/vectors.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -fno-builtin -c $(ROOT)/tests/host/test_math.c -o $@.o
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(HOST_FLOAT_FLAGS) -include $(ROOT)/tests/host/math/names.h $@.o \
		$(call src_paths,libc/src/math.c $(HOST_FLOAT_SRCS)) $(HOST_LDFLAGS) -lm -o $@

# PKG_BENCH times the decoders with clock_gettime: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_pkg: $(call src_paths,$(HOST_PKG_SRCS)) $(ROOT)/pkg/pkg.h $(ROOT)/pkg/pkgparse.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) -std=c11 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-Wall -Wextra -Werror -Wno-missing-prototypes -D_DEFAULT_SOURCE $(CEE_CFLAGS) -I$(ROOT)/pkg \
		$(call src_paths,$(HOST_PKG_SRCS)) $(HOST_LDFLAGS) -o $@

# test_linux and test_netparse time their conversions with clock_gettime (LINUX_BENCH, NETPARSE_BENCH): POSIX, which
# glibc hides under -std=c11, as for test_relsig.
$(HOST_OUT)/test_linux: $(call src_paths,$(HOST_LINUX_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/compat/linux $(call src_paths,$(HOST_LINUX_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_fdt: $(call src_paths,$(HOST_FDT_SRCS)) $(ROOT)/tools/fdt/fdt.h $(ROOT)/kernel/include/uapi/cosmo/hv_machine.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/tools/fdt $(call src_paths,$(HOST_FDT_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_vblk_dev: $(call src_paths,$(HOST_VBLK_SRCS)) $(ROOT)/userland/system/vblk.h $(ROOT)/userland/system/vq.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_VBLK_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_vnet_dev: $(call src_paths,$(HOST_VNET_SRCS)) $(ROOT)/userland/system/vnet.h $(ROOT)/userland/system/vq.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_VNET_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_hv: $(call src_paths,$(HOST_HV_SRCS)) $(ROOT)/kernel/arch/x86_64/include/x86/svm.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel/arch/x86_64/include $(call src_paths,$(HOST_HV_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_vmx: $(call src_paths,$(HOST_VMX_SRCS)) $(ROOT)/kernel/arch/x86_64/include/x86/vmx.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel/arch/x86_64/include $(call src_paths,$(HOST_VMX_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_hv_s2: $(call src_paths,$(HOST_HV_S2_SRCS)) $(ROOT)/kernel/arch/aarch64/include/aarch64/hv_s2.h $(ROOT)/kernel/include/arch/hv_s2_core.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel/arch/aarch64/include $(call src_paths,$(HOST_HV_S2_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_reloc_aarch64: $(call src_paths,$(HOST_RELOC_A64_SRCS)) $(ROOT)/kernel/arch/aarch64/include/aarch64/modreloc.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel/arch/aarch64/include $(call src_paths,$(HOST_RELOC_A64_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_reloc_x86_64: $(call src_paths,$(HOST_RELOC_X64_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_RELOC_X64_SRCS)) $(HOST_LDFLAGS) -o $@

# test_virtq, test_usbdesc and test_acpi time their decoders with clock_gettime (VIRTQ_BENCH, USBDESC_BENCH,
# ACPI_BENCH): POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_virtq: $(call src_paths,$(HOST_VIRTQ_SRCS)) $(ROOT)/drivers/include/drivers/virtio.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/drivers/include $(call src_paths,$(HOST_VIRTQ_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_netparse: $(call src_paths,$(HOST_NETPARSE_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(call src_paths,$(HOST_NETPARSE_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_elf: $(call src_paths,$(HOST_ELF_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(call src_paths,$(HOST_ELF_SRCS)) $(HOST_LDFLAGS) -o $@

# Their cosmo/syscall.h is the tests' (tests/host/syslogd), before libc's.
$(HOST_OUT)/test_syslogd: $(call src_paths,$(HOST_SYSLOGD_SRCS)) $(ROOT)/tests/host/syslogd/cosmo/syscall.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/syslogd $(call src_paths,$(HOST_SYSLOGD_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/pkgpack: $(call src_paths,$(HOST_PKGPACK_SRCS)) $(ROOT)/tests/host/pkgpack/cosmo/syscall.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/pkgpack $(call src_paths,$(HOST_PKGPACK_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_wallclock: $(call src_paths,$(HOST_WALLCLOCK_SRCS)) $(ROOT)/kernel/include/kernel/timer.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_WALLCLOCK_SRCS)) $(HOST_LDFLAGS) -o $@
# Their cosmo/syscall.h is the tests' (tests/host/netcfg), before libc's.
$(HOST_OUT)/test_netcfg: $(call src_paths,$(HOST_NETCFG_SRCS)) $(ROOT)/tests/host/netcfg/cosmo/syscall.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/netcfg $(call src_paths,$(HOST_NETCFG_SRCS)) $(HOST_LDFLAGS) -o $@
$(HOST_OUT)/test_vmnet: $(call src_paths,$(HOST_VMNET_SRCS)) $(ROOT)/tests/host/netcfg/cosmo/syscall.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/netcfg $(call src_paths,$(HOST_VMNET_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_ip: $(call src_paths,$(HOST_IP_SRCS)) $(ROOT)/tests/host/netcfg/cosmo/syscall.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/netcfg $(call src_paths,$(HOST_IP_SRCS)) $(HOST_LDFLAGS) -o $@
$(HOST_OUT)/test_wifi: $(call src_paths,$(HOST_WIFI_SRCS)) $(ROOT)/tests/host/netcfg/cosmo/syscall.h $(ROOT)/tests/host/wifi/termios.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/netcfg -I$(ROOT)/tests/host/wifi $(call src_paths,$(HOST_WIFI_SRCS)) $(HOST_LDFLAGS) -o $@
$(HOST_OUT)/test_nft: $(call src_paths,$(HOST_NFT_SRCS)) $(ROOT)/tests/host/netcfg/cosmo/syscall.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/tests/host/netcfg $(call src_paths,$(HOST_NFT_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_aml: $(call src_paths,$(HOST_AML_SRCS)) $(wildcard $(ROOT)/tests/host/aml/*.h) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_AML_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_acpi_devices: $(call src_paths,$(HOST_ACPIDEV_SRCS)) $(wildcard $(ROOT)/tests/host/aml/*.h) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include $(call src_paths,$(HOST_ACPIDEV_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_spec: $(call src_paths,$(HOST_SPEC_SRCS) kernel/arch/aarch64/spec.c) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(CEE_GEN) -I$(ROOT)/kernel/arch/aarch64/include $(call src_paths,$(HOST_SPEC_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_turn: $(call src_paths,$(HOST_TURN_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_programs: $(call src_paths,$(HOST_PROGRAMS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_loopdev: $(call src_paths,$(HOST_LOOPDEV_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_disknodes: $(call src_paths,$(HOST_DISKNODES_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_swap: $(call src_paths,$(HOST_SWAP_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_smbios: $(call src_paths,$(HOST_SMBIOS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(call src_paths,$(HOST_SMBIOS_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_acpi: $(call src_paths,$(HOST_ACPI_SRCS)) $(ROOT)/drivers/acpi/acpi_internal.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/drivers/acpi $(call src_paths,$(HOST_ACPI_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_usbdesc: $(call src_paths,$(HOST_USBDESC_SRCS)) $(ROOT)/drivers/include/drivers/usb.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/drivers/include $(call src_paths,$(HOST_USBDESC_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsparse: $(call src_paths,$(HOST_CFSPARSE_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(call src_paths,$(HOST_CFSPARSE_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsreach: $(call src_paths,$(HOST_CFSREACH_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsclone: $(call src_paths,$(HOST_CFSCLONE_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsrollback: $(call src_paths,$(HOST_CFSROLLBACK_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsscrub: $(call src_paths,$(HOST_CFSSCRUB_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfscrypt: $(call src_paths,$(HOST_CFSCRYPT_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsresilver: $(call src_paths,$(HOST_CFSRESILVER_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsmember: $(call src_paths,$(HOST_CFSMEMBER_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfscheck: $(call src_paths,$(HOST_CFSCHECK_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfssnap: $(call src_paths,$(HOST_CFSSNAP_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsbuf: $(call src_paths,$(HOST_CFSBUF_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsalloc: $(call src_paths,$(HOST_CFSALLOC_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfscommit: $(call src_paths,$(HOST_CFSCOMMIT_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsformat: $(call src_paths,$(HOST_CFSFORMAT_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfscorrupt: $(call src_paths,$(HOST_CFSCORRUPT_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfshooks: $(call src_paths,$(HOST_CFSHOOKS_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsdir: $(call src_paths,$(HOST_CFSDIR_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsdirblk: $(call src_paths,$(HOST_CFSDIRBLK_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsvnode: $(call src_paths,$(HOST_CFSVNODE_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsfile: $(call src_paths,$(HOST_CFSFILE_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsdata: $(call src_paths,$(HOST_CFSDATA_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -UCONFIG_SELFTEST -DCONFIG_SELFTEST=1 -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfsmap: $(call src_paths,$(HOST_CFSMAP_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -UCONFIG_SELFTEST -DCONFIG_SELFTEST=1 -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfscsum: $(call src_paths,$(HOST_CFSCSUM_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfssnapctl: $(call src_paths,$(HOST_CFSSNAPCTL_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cfscore: $(call src_paths,$(HOST_CFSCORE_SRCS)) $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_internal.h \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_handles: $(call src_paths,$(HOST_HANDLES_SRCS)) $(ROOT)/kernel/include/kernel/object.h $(ROOT)/kernel/include/kernel/handle.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_HANDLES_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_mbr: $(call src_paths,$(HOST_MBR_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(call src_paths,$(HOST_MBR_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/fat/fat32k.txt: $(ROOT)/tests/host/fat_images.py
	$(call log,FATIMG,$(dir $@))
	$(Q)$(PYTHON) $< $(dir $@)

$(HOST_OUT)/fat/exfat128k.txt: $(ROOT)/tests/host/exfat_images.py $(ROOT)/tests/host/fat_images.py
	$(call log,EXFATIMG,$(dir $@))
	$(Q)$(PYTHON) $< $(dir $@)

$(HOST_OUT)/test_fat: $(call src_paths,$(HOST_FAT_SRCS)) $(ROOT)/tests/host/fs_host.h $(ROOT)/tests/host/fs_files.h $(HOST_OUT)/fat/fat32k.txt $(HOST_OUT)/fat/exfat128k.txt | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DFAT_IMAGES='"$(HOST_OUT)/fat"' $(call src_paths,$(HOST_FAT_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/ext/ext4-journal.txt: $(ROOT)/tests/host/ext_images.py $(ROOT)/tests/host/fat_images.py $(ROOT)/tests/host/ext_volumes.xz
	$(call log,EXTIMG,$(dir $@))
	$(Q)$(PYTHON) $< $(dir $@)

$(HOST_OUT)/test_ext: $(call src_paths,$(HOST_EXT_SRCS)) $(ROOT)/tests/host/fs_host.h $(ROOT)/tests/host/fs_files.h $(ROOT)/tests/host/fs_damage.h $(HOST_OUT)/ext/ext4-journal.txt | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DEXT_IMAGES='"$(HOST_OUT)/ext"' $(call src_paths,$(HOST_EXT_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/iso/hand.txt: $(ROOT)/tests/host/iso_images.py $(ROOT)/tests/host/ext_images.py $(ROOT)/tests/host/fat_images.py $(ROOT)/tests/host/iso_volumes.xz
	$(call log,ISOIMG,$(dir $@))
	$(Q)$(PYTHON) $< $(dir $@)

$(HOST_OUT)/test_iso: $(call src_paths,$(HOST_ISO_SRCS)) $(ROOT)/tests/host/fs_host.h $(ROOT)/tests/host/fs_files.h $(ROOT)/tests/host/fs_damage.h $(HOST_OUT)/iso/hand.txt | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DISO_IMAGES='"$(HOST_OUT)/iso"' $(call src_paths,$(HOST_ISO_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_seccomp: $(call src_paths,$(HOST_SECCOMP_SRCS)) $(ROOT)/kernel/include/kernel/thread.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -DARCH_X86_64=1 $(call src_paths,$(HOST_SECCOMP_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_audit: $(call src_paths,$(HOST_AUDIT_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_AUDIT_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_cred: $(call src_paths,$(HOST_CRED_SRCS)) $(ROOT)/kernel/include/kernel/cred.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_CRED_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_sync: $(call src_paths,$(HOST_SYNC_SRCS)) $(ROOT)/tests/host/sync_sched.h $(ROOT)/kernel/include/kernel/wait.h $(ROOT)/kernel/include/kernel/mutex.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -pthread $(call src_paths,$(HOST_SYNC_SRCS)) $(HOST_LDFLAGS) -pthread -o $@

$(HOST_OUT)/test_quiesce: $(call src_paths,$(HOST_QUIESCE_SRCS)) $(ROOT)/kernel/include/kernel/quiesce_core.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -pthread $(call src_paths,$(HOST_QUIESCE_SRCS)) $(HOST_LDFLAGS) -pthread -o $@

$(HOST_OUT)/test_lockdep: $(call src_paths,$(HOST_LOCKDEP_SRCS)) $(ROOT)/kernel/include/kernel/lockdep_core.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_LOCKDEP_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_lockup: $(call src_paths,$(HOST_LOCKUP_SRCS)) $(ROOT)/kernel/include/kernel/lockup_core.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_LOCKUP_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_chacha20: $(call src_paths,$(HOST_CHACHA_SRCS)) $(ROOT)/kernel/include/kernel/chacha20.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_keyslot: $(call src_paths,$(HOST_KEYSLOT_SRCS)) $(ROOT)/userland/lib/keyslot.h \
	$(ROOT)/userland/lib/argon2.h $(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h \
	$(ROOT)/userland/lib/secret.c $(ROOT)/userland/lib/secret.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter-out %/secret.c,$(filter %.c,$^)) $(HOST_LDFLAGS) -o $@   # the test includes secret.c

$(HOST_OUT)/test_loopback: $(call src_paths,$(HOST_LOOPBACK_SRCS)) $(ROOT)/kernel/include/kernel/netif.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_arp: $(call src_paths,$(HOST_ARP_SRCS)) $(ROOT)/kernel/include/kernel/net/ether.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_nd: $(call src_paths,$(HOST_ND_SRCS)) $(ROOT)/kernel/include/kernel/net/ip.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# The kernel's string.c under other names, as x86-64 has it and as AArch64 does; it is freestanding, as in the kernel.
STRING_NAMES := memcpy memmove memset memcmp memchr strlen strnlen strcmp strncmp strlcpy strchr strstr
HOST_TESTS += $(HOST_OUT)/test_string
$(HOST_OUT)/test_string: $(call src_paths,$(HOST_COMMON_SRCS) tests/host/test_string.c) $(ROOT)/kernel/core/string.c
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -ffreestanding $(foreach n,$(STRING_NAMES),-D$(n)=w_$(n)) -c $(ROOT)/kernel/core/string.c -o $@.w.o
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -ffreestanding -DSTRING_ALIKE $(foreach n,$(STRING_NAMES),-D$(n)=a_$(n)) -c $(ROOT)/kernel/core/string.c -o $@.a.o
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter-out %/kernel/core/string.c,$^) $@.w.o $@.a.o $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_diskid: $(call src_paths,$(HOST_DISKID_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_ipv6: $(call src_paths,$(HOST_IPV6_SRCS)) $(ROOT)/kernel/include/kernel/net/ip.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_addr6: $(call src_paths,$(HOST_ADDR6_SRCS)) $(ROOT)/kernel/include/kernel/net/ip.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_ipv4: $(call src_paths,$(HOST_IPV4_SRCS)) $(ROOT)/kernel/include/kernel/net/ip.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_udp: $(call src_paths,$(HOST_UDP_SRCS)) $(ROOT)/kernel/include/kernel/net/udp.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_raw: $(call src_paths,$(HOST_RAW_SRCS)) $(ROOT)/kernel/include/kernel/net/raw.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_netlink: $(call src_paths,$(HOST_NETLINK_SRCS)) $(ROOT)/kernel/include/kernel/socket.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_sysfs: $(call src_paths,$(HOST_SYSFS_SRCS)) $(ROOT)/kernel/include/kernel/vfs.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_fw: $(call src_paths,$(HOST_FW_SRCS)) $(ROOT)/kernel/include/kernel/net/fw.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_nat: $(call src_paths,$(HOST_NAT_SRCS)) $(ROOT)/kernel/include/kernel/net/nat.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_socket: $(call src_paths,$(HOST_SOCKET_SRCS)) $(ROOT)/kernel/include/kernel/socket.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_tcp: $(call src_paths,$(HOST_TCP_SRCS)) $(ROOT)/kernel/include/kernel/net/tcp.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/tests/fuzz -D_DEFAULT_SOURCE -DTCP_HOST_TEST=1 $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_tcp_link: $(call src_paths,$(HOST_TCP_LINK_SRCS)) $(ROOT)/kernel/include/kernel/net/tcp.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/tests/fuzz -D_DEFAULT_SOURCE -DTCP_HOST_TEST=1 -UCONFIG_SELFTEST -DCONFIG_SELFTEST=1 $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# TCP with a real peer, for tools/tcp-linux-peer.py: not a test, and not built by default.
$(HOST_OUT)/tcp_peer: $(call src_paths,$(filter-out tests/host/test_tcp.c,$(HOST_TCP_SRCS)) tests/host/tcp_peer.c) $(ROOT)/kernel/include/kernel/net/tcp.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/tests/fuzz -D_DEFAULT_SOURCE -DTCP_HOST_TEST=1 -UCONFIG_SELFTEST -DCONFIG_SELFTEST=1 $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_dhcp: $(call src_paths,$(HOST_DHCP_SRCS)) $(ROOT)/kernel/include/kernel/net/dhcp.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/tests/fuzz -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -Wl,--wrap=spin_unlock_irqrestore -o $@

$(HOST_OUT)/test_tapsvc: $(call src_paths,$(HOST_TAPSVC_SRCS)) $(ROOT)/kernel/include/kernel/net/tapsvc.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/tests/fuzz -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_tap: $(call src_paths,$(HOST_TAP_SRCS)) $(ROOT)/kernel/include/kernel/net/tap.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_procfs: $(call src_paths,$(HOST_PROCFS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -D'PROCFS_COMPILER="host cc"' -I$(ROOT)/kernel-services/filesystem/procfs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_memdev: $(call src_paths,$(HOST_MEMDEV_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_mountns: $(call src_paths,$(HOST_MOUNTNS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel-services/vfs -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_blkctl: $(call src_paths,$(HOST_BLKCTL_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# Fault injection on, so the injected readpage failure is the test's to make.
$(HOST_OUT)/test_pagecache: $(call src_paths,$(HOST_PAGECACHE_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -UCONFIG_FAULTINJECT -DCONFIG_FAULTINJECT=1 -D_DEFAULT_SOURCE $(filter %.c,$^) \
		$(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_ramfs: $(call src_paths,$(HOST_RAMFS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_fsctl: $(call src_paths,$(HOST_FSCTL_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel-services/vfs -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_vfs: $(call src_paths,$(HOST_VFS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel-services/vfs -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_overlay: $(call src_paths,$(HOST_OVERLAY_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel-services/vfs -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_spawn_request: $(call src_paths,$(HOST_SPAWN_REQUEST_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_procnet: $(call src_paths,$(HOST_PROCNET_SRCS)) $(ROOT)/kernel/include/kernel/net/procnet.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_netif: $(call src_paths,$(HOST_NETIF_SRCS)) $(ROOT)/kernel/include/kernel/netif.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/network $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_netdev: $(call src_paths,$(HOST_NETDEV_SRCS)) $(ROOT)/kernel/include/kernel/netif.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(ROOT)/kernel-services/network $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_netport: $(call src_paths,$(HOST_NETPORT_SRCS)) $(ROOT)/kernel/include/kernel/net/tap.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_wlan: $(call src_paths,$(HOST_WLAN_SRCS)) $(ROOT)/tests/host/wpa_vectors.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_wlansta: $(call src_paths,$(HOST_WLANSTA_SRCS)) $(ROOT)/tests/host/wpa_vectors.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_wpa: $(call src_paths,$(HOST_WPA_SRCS)) $(ROOT)/tests/host/wpa_vectors.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# MBUF_BENCH times the packet buffers with clock_gettime: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_mbuf: $(call src_paths,$(HOST_MBUF_SRCS)) $(ROOT)/kernel/include/kernel/mbuf.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# ETHER_BENCH times the framing with clock_gettime: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_ether: $(call src_paths,$(HOST_ETHER_SRCS)) $(ROOT)/kernel/include/kernel/net/ether.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# INET_BENCH times the helpers with clock_gettime: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_inet: $(call src_paths,$(HOST_INET_SRCS)) $(ROOT)/kernel/include/kernel/net/inet.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# CKSUM_BENCH times the checksum with clock_gettime: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_cksum: $(call src_paths,$(HOST_CKSUM_SRCS)) $(ROOT)/kernel/include/kernel/net/cksum.h \
		$(ROOT)/kernel/include/kernel/mbuf.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# LZ4_BENCH times the decoder with clock_gettime: POSIX, which glibc hides under -std=c11.
$(HOST_OUT)/test_lz4: $(call src_paths,$(HOST_LZ4_SRCS)) $(ROOT)/kernel/include/kernel/lz4.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# The format header is the thing under test here: without it as a
# prerequisite a stale binary passes an assertion the header no longer
# satisfies, which is exactly what happened when the version last moved.
$(HOST_OUT)/test_cosmofs: $(call src_paths,$(HOST_COSMOFS_SRCS)) \
	$(ROOT)/kernel-services/filesystem/cosmofs/cosmofs_format.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/kernel-services/filesystem/cosmofs $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

# The driver's C with its register accessors' callers (not their definitions, the lines that begin `static`) given the
# test's, and without its module entry, whose section only ELF has.
$(HOST_OUT)/rtl8168_host.c: $(call src_paths,drivers/network/rtl8168.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_rtl8168: $(HOST_OUT)/rtl8168_host.c $(call src_paths,$(HOST_RTL8168_SRCS)) $(ROOT)/tests/host/sim_rtl8168.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_rtl8168.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/rtl8125_host.c: $(call src_paths,drivers/network/rtl8125.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_rtl8125: $(HOST_OUT)/rtl8125_host.c $(call src_paths,$(HOST_RTL8125_SRCS)) $(ROOT)/tests/host/sim_rtl8125.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_rtl8125.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/ena_host.c: $(call src_paths,drivers/network/ena.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_ena: $(HOST_OUT)/ena_host.c $(call src_paths,$(HOST_ENA_SRCS)) $(ROOT)/tests/host/sim_ena.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_ena.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/gve_host.c: $(call src_paths,drivers/network/gve.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_gve: $(HOST_OUT)/gve_host.c $(call src_paths,$(HOST_GVE_SRCS)) $(ROOT)/tests/host/sim_gve.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_gve.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/iwm_host.c: $(call src_paths,drivers/network/iwm.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_iwm: $(HOST_OUT)/iwm_host.c $(call src_paths,$(HOST_IWM_SRCS)) $(ROOT)/tests/host/sim_iwm.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_iwm.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/virtio_scsi_host.c: $(call src_paths,drivers/virtio/virtio_scsi.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_virtio_scsi: $(HOST_OUT)/virtio_scsi_host.c $(call src_paths,$(HOST_VIRTIO_SCSI_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/vmxnet3_host.c: $(call src_paths,drivers/network/vmxnet3.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_vmxnet3: $(HOST_OUT)/vmxnet3_host.c $(call src_paths,$(HOST_VMXNET3_SRCS)) $(ROOT)/tests/host/sim_vmxnet3.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_vmxnet3.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/igb_host.c: $(call src_paths,drivers/network/igb.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_igb: $(HOST_OUT)/igb_host.c $(call src_paths,$(HOST_IGB_SRCS)) $(ROOT)/tests/host/sim_igb.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_igb.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/hda_host.c: $(call src_paths,drivers/audio/hda.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_sound: $(HOST_OUT)/hda_host.c $(call src_paths,$(HOST_SOUND_SRCS)) $(ROOT)/tests/host/sim_hda.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_hda.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_alsa: $(call src_paths,$(HOST_ALSA_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE -I$(CEE_GEN) $(call src_paths,$(HOST_ALSA_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/tpm_host.c: $(call src_paths,drivers/acpi/tpm.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^static /!s/ceeF_\([rw][dr]\)\([0-9]*\)(/sim_\1\2(/g' $< > $@

$(HOST_OUT)/test_tpm: $(HOST_OUT)/tpm_host.c $(call src_paths,$(HOST_TPM_SRCS)) $(ROOT)/tests/host/sim_tpm.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -include $(ROOT)/tests/host/sim_tpm.h -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/usb_audio_host.c: $(call src_paths,drivers/usb/usb_audio.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_usb_audio: $(HOST_OUT)/usb_audio_host.c $(call src_paths,$(HOST_USB_AUDIO_SRCS)) $(ROOT)/drivers/include/drivers/usb.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/usb_ether_host.c: $(call src_paths,drivers/usb/usb_ether.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_usb_ether: $(HOST_OUT)/usb_ether_host.c $(call src_paths,$(HOST_USB_ETHER_SRCS)) $(ROOT)/drivers/include/drivers/usb.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/usb_hid_host.c: $(call src_paths,drivers/usb/usb_hid.c) | $(CEE_STAMP)
	$(call log,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)sed -e '/^COSMO_MODULE(/d' $< > $@

$(HOST_OUT)/test_usb_hid: $(HOST_OUT)/usb_hid_host.c $(call src_paths,$(HOST_USB_HID_SRCS)) $(ROOT)/drivers/include/drivers/usb.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -I$(ROOT)/drivers/include -D_DEFAULT_SOURCE $(filter %.c,$^) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_conterm: $(call src_paths,$(HOST_CONTERM_SRCS)) $(ROOT)/kernel/include/kernel/fbcon.h $(ROOT)/kernel/include/kernel/font.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -UCONFIG_SELFTEST -DCONFIG_SELFTEST=1 $(call src_paths,$(HOST_CONTERM_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_screen: $(call src_paths,$(HOST_SCREEN_SRCS)) $(ROOT)/kernel/include/kernel/fbcon.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) $(call src_paths,$(HOST_SCREEN_SRCS)) $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_vmbus: $(call src_paths,$(HOST_VMBUS_SRCS)) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -D_DEFAULT_SOURCE $(call src_paths,$(HOST_VMBUS_SRCS)) $(HOST_LDFLAGS) -o $@

.PHONY: host-test
host-test: $(HOST_TESTS) $(HOST_OUT)/pkgpack
	$(Q)for t in $(HOST_TESTS); do echo "== $$t"; ASAN_OPTIONS=detect_leaks=0 $$t || exit 1; done
	@echo "== $(ROOT)/tests/host/test_fetch_pinned.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_fetch_pinned.py
	@echo "== $(ROOT)/tests/host/test_analysis_gate.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_analysis_gate.py
	@echo "== $(ROOT)/tools/cosmofs_key.py --self-test"
	$(Q)$(PYTHON) $(ROOT)/tools/cosmofs_key.py --self-test
	@echo "== $(ROOT)/tests/host/test_run_guide.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_run_guide.py
	@echo "== $(ROOT)/tests/host/test_release_version.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_release_version.py
	@echo "== $(ROOT)/tests/host/test_mkvmimages.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_mkvmimages.py
	@echo "== $(ROOT)/tests/host/test_seed.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_seed.py $(HOST_OUT)/test_seed
	@echo "== $(ROOT)/tests/host/test_ports_tree.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_ports_tree.py
	@echo "== $(ROOT)/tests/host/test_pkgpack.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_pkgpack.py $(HOST_OUT)/pkgpack
	@echo "== $(ROOT)/tests/host/test_boot_harness.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_boot_harness.py
	@echo "== $(ROOT)/tests/host/test_ci_gate.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_ci_gate.py
	@echo "== $(ROOT)/tests/host/test_publish_repo.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_publish_repo.py
	@echo "== $(ROOT)/tests/host/test_pkgbuild_libs.py"
	$(Q)CC="$(CC)" $(PYTHON) $(ROOT)/tests/host/test_pkgbuild_libs.py
	@echo "== $(ROOT)/tests/host/test_pkgbuild_pack.py"
	$(Q)$(PYTHON) $(ROOT)/tests/host/test_pkgbuild_pack.py
	@echo "== $(ROOT)/tests/boot/test_firmware_stall.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_firmware_stall.py
	@echo "== $(ROOT)/tests/boot/test_boot_deadline.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_boot_deadline.py
	@echo "== $(ROOT)/tests/boot/test_stall_diag.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_stall_diag.py
	@echo "== $(ROOT)/tests/boot/test_nettest_deadline.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_nettest_deadline.py
	@echo "== $(ROOT)/tests/boot/test_boot_reads.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_boot_reads.py
	@echo "== $(ROOT)/tests/boot/test_soak_verdict.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_soak_verdict.py
	@echo "== $(ROOT)/tests/boot/test_usertest_sections.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_usertest_sections.py
	@echo "== $(ROOT)/tests/boot/test_selftest_budgets.py"
	$(Q)$(PYTHON) $(ROOT)/tests/boot/test_selftest_budgets.py
	@echo "== $(ROOT)/tests/boot/test_module_symbols.py"
	$(Q)COSMO_CC=$(CC) COSMO_SYMBOLIZER=$(LLVM_PREFIX)llvm-symbolizer $(PYTHON) $(ROOT)/tests/boot/test_module_symbols.py

# cosmo-fetch (ports/mbedtls/README.md) built for the host on the same
# mbedTLS release and configuration, with ASan and UBSan, and run against
# local TLS servers (tests/host/test_fetch.py): the certificate, pin,
# redirect, plain-HTTP, range and size cases. Its own target: it needs the
# pinned mbedTLS archive and OpenSSL 3.4 or later for the test certificates.
HOST_MBEDTLS := $(HOST_OUT)/mbedtls
HOST_MBEDTLS_LIBS := $(HOST_MBEDTLS)/library/libmbedtls.a $(HOST_MBEDTLS)/library/libmbedx509.a \
	$(HOST_MBEDTLS)/library/libmbedcrypto.a

$(HOST_MBEDTLS_LIBS) &: $(MBEDTLS_TAR) $(ROOT)/ports/mbedtls/cosmo_config.h
	$(call log,HOSTMBEDTLS,$(MBEDTLS_VERSION))
	$(Q)rm -rf $(HOST_MBEDTLS)
	$(Q)mkdir -p $(HOST_MBEDTLS)
	$(Q)tar -xjf $(MBEDTLS_TAR) -C $(HOST_MBEDTLS) --strip-components=1
	$(Q)$(MAKE) -s -C $(HOST_MBEDTLS)/library CC=$(HOST_CC) \
		CFLAGS="-O1 -g -I$(ROOT)/ports/mbedtls -DMBEDTLS_USER_CONFIG_FILE='<cosmo_config.h>'" \
		libmbedcrypto.a libmbedx509.a libmbedtls.a > $(HOST_MBEDTLS)/build.log 2>&1 \
		|| { tail -40 $(HOST_MBEDTLS)/build.log; exit 1; }

$(HOST_OUT)/cosmo-fetch: $(ROOT)/ports/mbedtls/cosmo-fetch.c $(TLS_COMMON) $(HOST_MBEDTLS_LIBS)
	$(call log,HOSTCC,$@)
	$(Q)$(HOST_CC) -std=gnu11 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-Wall -Wextra -Werror -I$(ROOT)/ports/mbedtls -I$(HOST_MBEDTLS)/include \
		-DMBEDTLS_USER_CONFIG_FILE='<cosmo_config.h>' $< $(ROOT)/ports/mbedtls/tls_common.c $(ROOT)/ports/mbedtls/entropy.c $(HOST_MBEDTLS_LIBS) \
		$(HOST_LDFLAGS) -o $@

.PHONY: host-test-fetch
host-test-fetch: $(HOST_OUT)/cosmo-fetch
	$(Q)ASAN_OPTIONS=detect_leaks=0 $(PYTHON) $(ROOT)/tests/host/test_fetch.py --fetch $(HOST_OUT)/cosmo-fetch \
		--workdir $(HOST_OUT)/fetch-test

# Keep TSan in a distinct binary: it cannot be combined with ASan.
$(HOST_OUT)/test_lockdep_threads: $(ROOT)/tests/host/test_lockdep_threads.c $(ROOT)/kernel/include/kernel/lockdep_core.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -pthread $< $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_lockdep_threads_tsan: $(ROOT)/tests/host/test_lockdep_threads.c $(ROOT)/kernel/include/kernel/lockdep_core.h | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(filter-out $(HOST_LDFLAGS) -fno-sanitize-recover=undefined,$(HOST_CFLAGS)) -fsanitize=thread -pthread $< -o $@

.PHONY: host-test-lockdep-tsan
host-test-lockdep-tsan: $(HOST_OUT)/test_lockdep_threads_tsan
	$(Q)TSAN_OPTIONS=halt_on_error=1 $<

# The epoch core under TSan (docs/kernel/quiesce/testing.md, "Memory
# ordering"). TSan checks that every reader access happens-before the free
# through the protocol's own atomics, so it reports a missing pairing even
# on a run where the hardware reordered nothing. The two negative controls
# build the same test with one pairing weakened to relaxed -- the
# publisher's release (Q2) or the waiter's acquire (W2) -- and must be
# reported: a TSan model that passes them both would prove nothing.
QUIESCE_TSAN_CFLAGS = $(filter-out $(HOST_LDFLAGS) -fno-sanitize-recover=undefined,$(HOST_CFLAGS)) -fsanitize=thread -pthread
QUIESCE_TSAN_DEPS = $(call src_paths,$(HOST_QUIESCE_SRCS)) $(ROOT)/kernel/include/kernel/quiesce_core.h

$(HOST_OUT)/test_quiesce_tsan: $(QUIESCE_TSAN_DEPS) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(QUIESCE_TSAN_CFLAGS) $(call src_paths,$(HOST_QUIESCE_SRCS)) -o $@

$(HOST_OUT)/test_quiesce_tsan_neg_q2: $(QUIESCE_TSAN_DEPS) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(QUIESCE_TSAN_CFLAGS) -DQUIESCE_MO_Q2=__ATOMIC_RELAXED $(call src_paths,$(HOST_QUIESCE_SRCS)) -o $@

$(HOST_OUT)/test_quiesce_tsan_neg_w2: $(QUIESCE_TSAN_DEPS) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(QUIESCE_TSAN_CFLAGS) -DQUIESCE_MO_W2=__ATOMIC_RELAXED $(call src_paths,$(HOST_QUIESCE_SRCS)) -o $@

.PHONY: host-test-quiesce-tsan
host-test-quiesce-tsan: $(HOST_OUT)/test_quiesce_tsan $(HOST_OUT)/test_quiesce_tsan_neg_q2 $(HOST_OUT)/test_quiesce_tsan_neg_w2
	$(Q)TSAN_OPTIONS=halt_on_error=1 $(HOST_OUT)/test_quiesce_tsan
	$(Q)for n in q2 w2; do \
		echo "== negative control: $$n relaxed (TSan must report a data race)"; \
		if TSAN_OPTIONS=halt_on_error=1 $(HOST_OUT)/test_quiesce_tsan_neg_$$n > $(HOST_OUT)/test_quiesce_tsan_neg_$$n.log 2>&1; then \
			echo "FAIL: the $$n-weakened model ran clean"; exit 1; \
		fi; \
		if ! grep -q "WARNING: ThreadSanitizer: data race" $(HOST_OUT)/test_quiesce_tsan_neg_$$n.log; then \
			echo "FAIL: the $$n-weakened model failed without a data-race report:"; \
			tail -20 $(HOST_OUT)/test_quiesce_tsan_neg_$$n.log; exit 1; \
		fi; \
		echo "ok: data race reported ($(HOST_OUT)/test_quiesce_tsan_neg_$$n.log)"; \
	done

HOST_INTERRUPT_SRCS := $(ROOT)/tests/host/test_interrupt.c $(ROOT)/kernel/interrupt/interrupt.c
$(HOST_OUT)/test_interrupt: $(HOST_INTERRUPT_SRCS) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(HOST_CFLAGS) -pthread $^ $(HOST_LDFLAGS) -o $@

$(HOST_OUT)/test_interrupt_tsan: $(HOST_INTERRUPT_SRCS) | $(CEE_STAMP)
	$(call log,HOSTCC,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(HOST_CC) $(filter-out $(HOST_LDFLAGS) -fno-sanitize-recover=undefined,$(HOST_CFLAGS)) -fsanitize=thread -pthread $^ -o $@

.PHONY: host-test-interrupt-tsan
host-test-interrupt-tsan: $(HOST_OUT)/test_interrupt_tsan
	$(Q)TSAN_OPTIONS=halt_on_error=1 $<

# These rules' prerequisites run on past one line, so the generation is added here.
$(HOST_OUT)/test_keyslot: | $(CEE_STAMP)
$(HOST_OUT)/test_cosmofs: | $(CEE_STAMP)
