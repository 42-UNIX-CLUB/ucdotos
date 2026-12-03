// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_PIDFD_H
#define _SYS_PIDFD_H
#include <sys/syscall.h>
#include <signal.h>
/* pidfd_open(2) and friends, as glibc 2.36 declares them. PIDFD_* come from abi/abi.h. */
int pidfd_open(pid_t pid, unsigned flags);
int pidfd_send_signal(int pidfd, int sig, siginfo_t *info, unsigned flags);
int pidfd_getfd(int pidfd, int targetfd, unsigned flags);
#endif
