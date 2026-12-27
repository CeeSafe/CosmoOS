/*
 * weak.c - What a host test gets for the parts of the kernel that it is not
 * about and does not stand in for itself: weak, so a test's own wins, and so
 * does the kernel's where a test links it. Each answers as on a machine
 * without containers.
 */

#include "harness.h"

#include <kernel/cred.h>
#include <kernel/net/ether.h>
#include <kernel/net/nat.h>
#include <kernel/net/raw.h>
#include <kernel/netif.h>
#include <kernel/vfs.h>

#define WEAK __attribute__((weak))

/* Whole privileges, as cred.cee has them while none is given up in part. */
WEAK bool cred_has(const struct credentials *c, uint32_t priv)
{
    return (c->privs & priv) == priv && priv != 0 && c->euid == 0;
}

/* Files: no device has a number, and no group keeps one from its programs. */
struct chrdev_ops;
uint64_t dev_number_note(const char *name, uint64_t ino, const struct chrdev_ops *ops, bool private_);
WEAK uint64_t dev_number_note(const char *name, uint64_t ino, const struct chrdev_ops *ops, bool private_)
{
    (void)name, (void)ino, (void)ops, (void)private_;
    return 0;
}
const struct chrdev_ops *dev_number_driver(uint64_t number);
WEAK const struct chrdev_ops *dev_number_driver(uint64_t number) { (void)number; return NULL; }
WEAK uint64_t disk_nodes_number_at(uint64_t ino) { (void)ino; return 0; }
struct vnode;
bool ramfs_chr_is(struct vnode *vn, uint64_t number);
WEAK bool ramfs_chr_is(struct vnode *vn, uint64_t number) { (void)vn, (void)number; return false; }

bool dev_filter_allows(uint32_t kind, uint64_t number, uint32_t access);
WEAK bool dev_filter_allows(uint32_t kind, uint64_t number, uint32_t access) { (void)kind, (void)number, (void)access; return true; }
void dev_filter_forget(uint32_t group);
WEAK void dev_filter_forget(uint32_t group) { (void)group; }
struct vnode;
bool pagecache_map_writes(struct vnode *vn);
WEAK bool pagecache_map_writes(struct vnode *vn) { (void)vn; return false; }
/* The network: one, whose loopback is interface 1, with nothing forwarded and no ping sockets for anybody. */
void arp_announce(struct netif *nif);
uint32_t netif_loopback_index(uint32_t net);
uint32_t netif_index_shown(uint32_t net, uint32_t index);
uint32_t netif_index_next(uint32_t net, uint32_t from);
uint32_t netif_flags_of(uint32_t net, uint32_t index);
bool netif_name_of(uint32_t net, uint32_t index, char *out);
bool netif_flags_set(uint32_t net, uint32_t index, uint32_t among, uint32_t on);
struct raw_pcb *raw_ping_new(struct socket *sock, uint8_t proto);
bool raw_is_ping(struct raw_pcb *pcb);
WEAK void arp_announce(struct netif *nif) { (void)nif; }
WEAK uint32_t netif_loopback_index(uint32_t net) { (void)net; return 1; }
WEAK uint32_t netif_index_shown(uint32_t net, uint32_t index) { (void)net; return index; }
WEAK uint32_t netif_index_next(uint32_t net, uint32_t from) { (void)net, (void)from; return 0; }
WEAK uint32_t netif_flags_of(uint32_t net, uint32_t index) { (void)net, (void)index; return 0; }
WEAK bool netif_name_of(uint32_t net, uint32_t index, char *out) { (void)net, (void)index, (void)out; return false; }
WEAK bool netif_flags_set(uint32_t net, uint32_t index, uint32_t among, uint32_t on)
{
    (void)net, (void)index, (void)among, (void)on;
    return false;
}
WEAK bool nat_pf_dialled(uint8_t proto, uint32_t *ip, uint16_t *port) { (void)proto, (void)ip, (void)port; return false; }
uint64_t netns_pings(void);
WEAK uint64_t netns_pings(void) { return 1; }
void netns_set_pings(uint64_t range);
WEAK void netns_set_pings(uint64_t range) { (void)range; }
WEAK struct raw_pcb *raw_ping_new(struct socket *sock, uint8_t proto) { (void)sock, (void)proto; return NULL; }
WEAK bool raw_is_ping(struct raw_pcb *pcb) { (void)pcb; return false; }

struct vnode *process_cwd_snapshot(char *path, size_t len);
WEAK struct vnode *process_cwd_snapshot(char *path, size_t len) { (void)path, (void)len; return NULL; }
WEAK void vnode_put(struct vnode *vn) { (void)vn; }
