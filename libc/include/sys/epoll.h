// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_EPOLL_H
#define _SYS_EPOLL_H
#include <sys/syscall.h>
#include <signal.h>
#include <time.h>
/* epoll(7). struct epoll_event, epoll_data_t and the EPOLL* constants come from abi/abi.h
 * (Linux values and layout). */
int epoll_create(int size);
int epoll_create1(int flags);
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev);
int epoll_wait(int epfd, struct epoll_event *evs, int max, int timeout_ms);
int epoll_pwait(int epfd, struct epoll_event *evs, int max, int timeout_ms, const sigset_t *mask);
int epoll_pwait2(int epfd, struct epoll_event *evs, int max, const struct timespec *timeout, const sigset_t *mask);
#endif
