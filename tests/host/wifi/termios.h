/* The terminal's settings as userland/system/wifi.cee sees them on CosmoOS (libc/include/termios.h), for
 * tests/host/test_wifi.c, whose functions tcgetattr and tcsetattr are: the host's own <termios.h> has other values
 * and another layout. */
#ifndef TEST_WIFI_TERMIOS_H
#define TEST_WIFI_TERMIOS_H

#include <uapi/cosmo/syscall.h>

typedef unsigned tcflag_t;

#define ECHO   COSMO_TTY_ECHO
#define ICANON COSMO_TTY_ICANON
#define ISIG   COSMO_TTY_ISIG

#define VMIN  0
#define VTIME 1
#define NCCS  2

struct termios {
    tcflag_t c_iflag;
    tcflag_t c_oflag;
    tcflag_t c_lflag;
    unsigned char c_cc[NCCS];
};

#define TCSANOW 0

int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int actions, const struct termios *t);

#endif
