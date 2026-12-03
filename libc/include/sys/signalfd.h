// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_SIGNALFD_H
#define _SYS_SIGNALFD_H
#include <sys/syscall.h>
#include <signal.h>
/* signalfd(2). struct signalfd_siginfo and SFD_* come from abi/abi.h. */
int signalfd(int fd, const sigset_t *mask, int flags);
#endif
