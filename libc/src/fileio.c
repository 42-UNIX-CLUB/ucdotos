// SPDX-License-Identifier: GPL-2.0-or-later
/* Wrappers for the kernel's file calls in kernel/fileio.c: sendfile, copy_file_range,
 * splice, tee, vmsplice, select and pselect, close_range, the advice calls, socketpair,
 * accept4, sendmmsg and recvmmsg, and the pseudo-terminal functions. */
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/sendfile.h>
#include <sys/uio.h>

#define S(nr, ...) __sysret(__syscall6(nr, __VA_ARGS__))
#define A(x) ((long)(x))

/* off_t is 32 bits here; the kernel takes a 64-bit offset by pointer, as Linux's sendfile64 */
ssize_t sendfile(int out, int in, off_t *off, size_t count) {
  if (!off) return S(SYS_sendfile, out, in, 0, (long)count, 0, 0);
  loff_t o = *off;
  long r = S(SYS_sendfile, out, in, A(&o), (long)count, 0, 0);
  if (r >= 0) *off = (off_t)o;
  return r;
}
ssize_t copy_file_range(int in, loff_t *oin, int out, loff_t *oout, size_t len, unsigned flags) {
  return S(SYS_copy_file_range, in, A(oin), out, A(oout), (long)len, (long)flags);
}
ssize_t splice(int in, loff_t *oin, int out, loff_t *oout, size_t len, unsigned flags) {
  return S(SYS_splice, in, A(oin), out, A(oout), (long)len, (long)flags);
}
ssize_t tee(int in, int out, size_t len, unsigned flags) { return S(SYS_tee, in, out, (long)len, (long)flags, 0, 0); }
ssize_t vmsplice(int fd, const struct iovec *iov, size_t n, unsigned flags) { return S(SYS_vmsplice, fd, A(iov), (long)n, (long)flags, 0, 0); }
int close_range(unsigned first, unsigned last, int flags) { return S(SYS_close_range, (long)first, (long)last, flags, 0, 0, 0); }
int posix_fadvise(int fd, off_t off, off_t len, int advice) { /* returns the error number, as POSIX says */
  long r = __syscall6(SYS_fadvise64, fd, off, len, advice, 0, 0);
  return r < 0 ? (int)-r : 0;
}
ssize_t readahead(int fd, off_t off, size_t count) { return S(SYS_readahead, fd, off, (long)count, 0, 0, 0); }
int sync_file_range(int fd, off_t off, off_t n, unsigned flags) { return S(SYS_sync_file_range, fd, off, n, (long)flags, 0, 0); }

/* ---- select and pselect: the kernel does the work, and writes the time left back
 * (select's timeval gets it, as Linux's does; pselect's timespec is const, so a copy) ---- */
int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv) {
  struct timespec ts, *tp = 0;
  if (tv) {
    if (tv->tv_sec < 0 || tv->tv_usec < 0) { errno = EINVAL; return -1; }
    ts.tv_sec = tv->tv_sec + tv->tv_usec / 1000000;
    ts.tv_nsec = (tv->tv_usec % 1000000) * 1000;
    tp = &ts;
  }
  long r = S(SYS_pselect6, nfds, A(rd), A(wr), A(ex), A(tp), 0);
  if (tv) { tv->tv_sec = ts.tv_sec; tv->tv_usec = ts.tv_nsec / 1000; }
  return r;
}
int pselect(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, const struct timespec *t, const unsigned long long *mask) {
  struct timespec ts, *tp = 0;
  if (t) { ts = *t; tp = &ts; }
  unsigned long sig[2] = {(unsigned long)mask, 8};
  return S(SYS_pselect6, nfds, A(rd), A(wr), A(ex), A(tp), mask ? A(sig) : 0);
}

/* ---- sockets ---- */
int socketpair(int domain, int type, int proto, int sv[2]) { return S(SYS_socketpair, domain, type, proto, A(sv), 0, 0); }
int accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags) { return S(SYS_accept4, fd, A(addr), A(len), flags, 0, 0); }
int sendmmsg(int fd, struct mmsghdr *vec, unsigned vlen, int flags) { return S(SYS_sendmmsg, fd, A(vec), (long)vlen, flags, 0, 0); }
int recvmmsg(int fd, struct mmsghdr *vec, unsigned vlen, int flags, struct timespec *t) { return S(SYS_recvmmsg, fd, A(vec), (long)vlen, flags, A(t), 0); }

/* ---- pseudo-terminals: /dev/ptmx gives a master, /dev/pts/N is its slave ---- */
int posix_openpt(int flags) {
  if (flags & ~(O_ACCMODE | O_NOCTTY | O_CLOEXEC)) { errno = EINVAL; return -1; }
  return open("/dev/ptmx", flags);
}
int ptsname_r(int fd, char *buf, size_t len) { /* returns the error number */
  unsigned n;
  long r = __syscall3(SYS_ioctl, fd, TIOCGPTN, &n);
  if (r < 0) return (int)-r;
  if (!buf) return EINVAL;
  if ((size_t)snprintf(buf, len, "/dev/pts/%u", n) >= len) return ERANGE;
  return 0;
}
char *ptsname(int fd) {
  static char name[32];
  int e = ptsname_r(fd, name, sizeof name);
  if (e) { errno = e; return 0; }
  return name;
}
int grantpt(int fd) { /* the slave already belongs to whoever opened the master, mode 0620 (kernel/tty.c) */
  unsigned n;
  long r = __syscall3(SYS_ioctl, fd, TIOCGPTN, &n);
  if (r == -ENOTTY) r = -EINVAL; /* not a master */
  return __sysret(r);
}
int unlockpt(int fd) {
  int zero = 0;
  long r = __syscall3(SYS_ioctl, fd, TIOCSPTLCK, &zero);
  if (r == -ENOTTY) r = -EINVAL;
  return __sysret(r);
}
