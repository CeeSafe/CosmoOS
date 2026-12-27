/* The one piece of Linux's <linux/vm_sockets.h> that ceesafec's runtime uses
 * (ports/ceesafec/README.md): the address of a virtio socket. musl has no
 * Linux kernel headers. The layout is Linux's user-space ABI. CosmoOS has no
 * such sockets: socket() refuses the family, and a program that asks for one
 * is told that it is unsupported. */
#ifndef COSMO_PORTS_LINUX_VM_SOCKETS_H
#define COSMO_PORTS_LINUX_VM_SOCKETS_H

#include <sys/socket.h>

#define VMADDR_CID_ANY  (-1U)
#define VMADDR_PORT_ANY (-1U)

struct sockaddr_vm {
    sa_family_t svm_family;
    unsigned short svm_reserved1;
    unsigned int svm_port;
    unsigned int svm_cid;
    unsigned char svm_flags;
    unsigned char svm_zero[sizeof(struct sockaddr) - sizeof(sa_family_t) - sizeof(unsigned short) -
                           2 * sizeof(unsigned int) - sizeof(unsigned char)];
};

#endif
