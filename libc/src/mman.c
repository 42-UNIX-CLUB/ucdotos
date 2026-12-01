// SPDX-License-Identifier: GPL-2.0-or-later
/* sys/mman.h: thin wrappers over kernel/mm.c */
#include <sys/mman.h>
#include <errno.h>

int madvise(void *a, size_t n, int adv) { return __sysret(__syscall3(SYS_madvise, a, n, adv)); }
int mincore(void *a, size_t n, unsigned char *v) { return __sysret(__syscall3(SYS_mincore, a, n, v)); }
int msync(void *a, size_t n, int fl) { return __sysret(__syscall3(SYS_msync, a, n, fl)); }
int mlock(const void *a, size_t n) { return __sysret(__syscall2(SYS_mlock, a, n)); }
int mlock2(const void *a, size_t n, unsigned fl) { return __sysret(__syscall3(SYS_mlock2, a, n, fl)); }
int munlock(const void *a, size_t n) { return __sysret(__syscall2(SYS_munlock, a, n)); }
int mlockall(int fl) { return __sysret(__syscall1(SYS_mlockall, fl)); }
int munlockall(void) { return __sysret(__syscall0(SYS_munlockall)); }

/* POSIX: returns an error number instead of setting errno. POSIX_MADV_DONTNEED is accepted
 * and ignored, as glibc does: POSIX lets it keep the contents, Linux's MADV_DONTNEED
 * would destroy them. */
int posix_madvise(void *a, size_t n, int adv) {
  if (adv < POSIX_MADV_NORMAL || adv > POSIX_MADV_DONTNEED) return EINVAL;
  if (adv == POSIX_MADV_DONTNEED) return 0;
  long r = __syscall3(SYS_madvise, a, n, adv);
  return r < 0 ? (int)-r : 0;
}
