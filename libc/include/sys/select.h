// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_SELECT_H
#define _SYS_SELECT_H
#include <stddef_extra.h>
#include <sys/syscall.h>
/* select() and pselect() are the kernel's pselect6 (kernel/fileio.c). fd_set has Linux's
 * size and layout; a process has at most 64 descriptors, so bits past that are never set
 * by a correct program (the kernel answers EBADF for them, as for any closed one). */
typedef long suseconds_t;
struct timeval { time_t tv_sec; suseconds_t tv_usec; };
#define FD_SETSIZE 1024
typedef struct { unsigned long fds_bits[FD_SETSIZE / (8 * sizeof(unsigned long))]; } fd_set;
#define __FD_W(fd) ((unsigned)(fd) / (8 * sizeof(unsigned long)))
#define __FD_B(fd) (1UL << ((unsigned)(fd) % (8 * sizeof(unsigned long))))
#define FD_ZERO(s) do { for (unsigned __i = 0; __i < sizeof((s)->fds_bits) / sizeof((s)->fds_bits[0]); __i++) (s)->fds_bits[__i] = 0; } while (0)
#define FD_SET(fd, s) ((s)->fds_bits[__FD_W(fd)] |= __FD_B(fd))
#define FD_CLR(fd, s) ((s)->fds_bits[__FD_W(fd)] &= ~__FD_B(fd))
#define FD_ISSET(fd, s) (((s)->fds_bits[__FD_W(fd)] & __FD_B(fd)) != 0)
struct timespec;
int select(int, fd_set *, fd_set *, fd_set *, struct timeval *);
int pselect(int, fd_set *, fd_set *, fd_set *, const struct timespec *, const unsigned long long *);
#endif
