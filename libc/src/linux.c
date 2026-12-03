// SPDX-License-Identifier: GPL-2.0-or-later
/* Wrappers for the Linux-only system calls: epoll, eventfd, signalfd, timerfd, inotify,
 * extended attributes, memfd_create, pidfds, file handles. Each is the system call and
 * errno, as in glibc. */
#include <errno.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/inotify.h>
#include <sys/xattr.h>
#include <sys/pidfd.h>
#include <sys/memfd.h>

#define S6(n, a, b, c, d, e, f) __sysret(__syscall6(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f)))

int epoll_create(int size) { if (size <= 0) { errno = EINVAL; return -1; } return epoll_create1(0); }
int epoll_create1(int flags) { return __sysret(__syscall1(SYS_epoll_create1, flags)); }
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev) { return __sysret(__syscall4(SYS_epoll_ctl, epfd, op, fd, ev)); }
int epoll_wait(int epfd, struct epoll_event *evs, int max, int ms) { return S6(SYS_epoll_pwait, epfd, evs, max, ms, 0, 0); }
int epoll_pwait(int epfd, struct epoll_event *evs, int max, int ms, const sigset_t *mask) {
  return S6(SYS_epoll_pwait, epfd, evs, max, ms, mask, mask ? 8 : 0);
}
int epoll_pwait2(int epfd, struct epoll_event *evs, int max, const struct timespec *t, const sigset_t *mask) {
  return S6(SYS_epoll_pwait2, epfd, evs, max, t, mask, mask ? 8 : 0);
}

int eventfd(unsigned initval, int flags) { return __sysret(__syscall2(SYS_eventfd2, initval, flags)); }
int eventfd_read(int fd, eventfd_t *v) { return __sysret(__syscall3(SYS_read, fd, v, 8)) == 8 ? 0 : -1; }
int eventfd_write(int fd, eventfd_t v) { return __sysret(__syscall3(SYS_write, fd, &v, 8)) == 8 ? 0 : -1; }

int signalfd(int fd, const sigset_t *mask, int flags) { return __sysret(__syscall4(SYS_signalfd4, fd, mask, 8, flags)); }

int timerfd_create(int clock, int flags) { return __sysret(__syscall2(SYS_timerfd_create, clock, flags)); }
int timerfd_settime(int fd, int flags, const struct itimerspec *nv, struct itimerspec *ov) {
  return __sysret(__syscall4(SYS_timerfd_settime, fd, flags, nv, ov));
}
int timerfd_gettime(int fd, struct itimerspec *cv) { return __sysret(__syscall2(SYS_timerfd_gettime, fd, cv)); }

int inotify_init(void) { return inotify_init1(0); }
int inotify_init1(int flags) { return __sysret(__syscall1(SYS_inotify_init1, flags)); }
int inotify_add_watch(int fd, const char *path, unsigned mask) { return __sysret(__syscall3(SYS_inotify_add_watch, fd, path, mask)); }
int inotify_rm_watch(int fd, int wd) { return __sysret(__syscall2(SYS_inotify_rm_watch, fd, wd)); }

int setxattr(const char *p, const char *n, const void *v, size_t s, int f) { return S6(SYS_setxattr, p, n, v, s, f, 0); }
int lsetxattr(const char *p, const char *n, const void *v, size_t s, int f) { return S6(SYS_lsetxattr, p, n, v, s, f, 0); }
int fsetxattr(int fd, const char *n, const void *v, size_t s, int f) { return S6(SYS_fsetxattr, fd, n, v, s, f, 0); }
ssize_t getxattr(const char *p, const char *n, void *v, size_t s) { return __sysret(__syscall4(SYS_getxattr, p, n, v, s)); }
ssize_t lgetxattr(const char *p, const char *n, void *v, size_t s) { return __sysret(__syscall4(SYS_lgetxattr, p, n, v, s)); }
ssize_t fgetxattr(int fd, const char *n, void *v, size_t s) { return __sysret(__syscall4(SYS_fgetxattr, fd, n, v, s)); }
ssize_t listxattr(const char *p, char *l, size_t s) { return __sysret(__syscall3(SYS_listxattr, p, l, s)); }
ssize_t llistxattr(const char *p, char *l, size_t s) { return __sysret(__syscall3(SYS_llistxattr, p, l, s)); }
ssize_t flistxattr(int fd, char *l, size_t s) { return __sysret(__syscall3(SYS_flistxattr, fd, l, s)); }
int removexattr(const char *p, const char *n) { return __sysret(__syscall2(SYS_removexattr, p, n)); }
int lremovexattr(const char *p, const char *n) { return __sysret(__syscall2(SYS_lremovexattr, p, n)); }
int fremovexattr(int fd, const char *n) { return __sysret(__syscall2(SYS_fremovexattr, fd, n)); }

int memfd_create(const char *name, unsigned flags) { return __sysret(__syscall2(SYS_memfd_create, name, flags)); }

int pidfd_open(pid_t pid, unsigned flags) { return __sysret(__syscall2(SYS_pidfd_open, pid, flags)); }
int pidfd_send_signal(int pidfd, int sig, siginfo_t *info, unsigned flags) { return __sysret(__syscall4(SYS_pidfd_send_signal, pidfd, sig, info, flags)); }
int pidfd_getfd(int pidfd, int targetfd, unsigned flags) { return __sysret(__syscall3(SYS_pidfd_getfd, pidfd, targetfd, flags)); }

int name_to_handle_at(int dirfd, const char *path, struct file_handle *h, int *mount_id, int flags) {
  return S6(SYS_name_to_handle_at, dirfd, path, h, mount_id, flags, 0);
}
int open_by_handle_at(int mountfd, struct file_handle *h, int flags) { return __sysret(__syscall3(SYS_open_by_handle_at, mountfd, h, flags)); }
