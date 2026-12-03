// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_INOTIFY_H
#define _SYS_INOTIFY_H
#include <sys/syscall.h>
/* inotify(7). struct inotify_event and IN_* come from abi/abi.h. */
int inotify_init(void);
int inotify_init1(int flags);
int inotify_add_watch(int fd, const char *path, unsigned mask);
int inotify_rm_watch(int fd, int wd);
#endif
