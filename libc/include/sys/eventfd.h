// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_EVENTFD_H
#define _SYS_EVENTFD_H
#include <sys/syscall.h>
/* eventfd(2). EFD_* come from abi/abi.h. */
typedef unsigned long long eventfd_t;
int eventfd(unsigned initval, int flags);
int eventfd_read(int fd, eventfd_t *value);
int eventfd_write(int fd, eventfd_t value);
#endif
