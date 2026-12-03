// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_TIMERFD_H
#define _SYS_TIMERFD_H
#include <sys/syscall.h>
#include <time.h>
/* timerfd_create(2). struct itimerspec and TFD_* come from abi/abi.h. */
int timerfd_create(int clockid, int flags);
int timerfd_settime(int fd, int flags, const struct itimerspec *new_value, struct itimerspec *old_value);
int timerfd_gettime(int fd, struct itimerspec *cur);
#endif
